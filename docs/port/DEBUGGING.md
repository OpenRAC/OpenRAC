# Debugging the port

What the native port ([port/](../../port/README.md)) offers for looking inside a
running game: an overlay over the game's picture, a per-frame dump for
automated checks, pause, single step and slow motion, and the `OPENRAC_*`
environment variables. All of it is in every build; none of it costs
anything worth measuring while it is off.

```sh
OPENRAC_DIRECT=1 OPENRAC_OVERLAY=frame,renderer \
  port/build/release/openrac-rac1-pal --data <data> --window --levels <levels> \
  --cards <scratch dir> --settings <scratch file> --skip-movies --level 0
```

## The overlay

**F3** shows and hides it. `--debug-overlay` or `OPENRAC_OVERLAY` shows it
from the start. It is a panel in the window's top left corner, drawn with
[Dear ImGui](https://github.com/ocornut/imgui) over the finished frame at
the window's own resolution. Until it is first shown nothing of it exists
(no ImGui context, no measurements beyond a few counters).

The keys below are the defaults; each is a shortcut changed in Controls, Hotkeys
([CONTROLS.md](CONTROLS.md#8-shortcuts)).

| Key | |
|---|---|
| F3 | show or hide the overlay |
| F4 | toggle enhanced graphics (probe GI, modern shadows and GTAO); preserves individual preferences |
| F5 | pause or resume the game |
| F6 | run one tick, then pause again |
| F7 / F8 | slower / faster: the game at 1/2, 1/4, 1/8, 1/16 of its speed |
| F12 | write the window without notification cards to `openrac_window_<tick>.png` in the Screenshots folder (the menu's Storage tab) |

Screenshots taken with Enhanced graphics enabled add `_enhanced` before `.png`. This applies
to F12, menu screenshots, `OPENRAC_SHOT`, and `OPENRAC_OVERLAY_SHOT`.

F5 to F8 and F12 work whether the overlay is shown or not. What the port says
over the game comes as notifications, cards that drop in at the top of the
picture (`debug_overlay::notify`, `port/game/common/debug/notifications.cpp`):
while the game is paused or slowed one says so and names the keys that undo it;
a screenshot, a recording and its report, a level that could not be read and a
mod's line (`play_notice`) are others. They wait while the menu is out. A
click or tap on a screenshot's or a report's card opens its folder (on Android,
the Files app; `platform/show_folder.h`); a tap on any card is never the
game's. On a touch screen a tap on the debug panel is the panel's too, not the
on-screen pad's.

The same keys and the port's settings are in one menu, whose entries are one
list (`port/game/common/menu_catalog.cpp`): an entry added there shows on every
system. On Windows, Linux and macOS its key (`menu_bar_key`, `` ` `` by default)
controller button (`menu_button`, Start+Select by default) slide a bar of tabs (Graphics,
Enhanced, Game, Controls, Developer, and a tab for each mod's own menu) down
from the window's top, with the tab's options in a window under it and, beside
them, what the option under the pointer or the focus does. The game waits while
it is open; Keep paused (Developer) keeps it so once the menu closes. Escape, B,
the controller button or the key again closes it; L1/R1 or Page Up/Down change tabs, and past the last
tab reach Quit game and Resume. Quit game asks first (in the drawer too), as
progress since the last save is lost; Y held for a second quits at once. The
mouse pointer shows only while the menu or one of the overlay's windows is out. The menu (and the
drawer) has soft sounds of its own, not the game's (`port/audio/ui_sounds.cpp`): rounded pops
in a small room for the focus moving, a press, back, a value at its end, opening, closing, another
tab; a held arrow's are thinned out, each
fading the one before. At the start a
notification names what opens it. `OPENRAC_MENU=TAB` (`graphics`, `enhanced`, `game`, `controls`,
`developer`) opens it on that tab from the start. On macOS the system's menu
bar keeps View, Sound and Developer as well. On Android the same entries are in
a drawer that slides in from the left (docs/port/ANDROID.md); `OPENRAC_DRAWER=1`
puts it in place of the desktop's menu, opened with the on-screen pad's options
button or Back.

F1, F2, F9, F10 and F11 keep their meanings (the level menu of developer
mode, the frame counter, volume, fullscreen). Escape pauses, as Start does;
the program ends when its window is closed (Cmd+Q on a Mac). On a Mac
laptop the F keys need Fn held, unless "Use F1, F2, etc. keys as standard
function keys" is on in the keyboard settings. The mouse works on the overlay;
the game does not use it. Keys go to the game unless a text field of the
overlay is being typed in.

The first lines are always there: game, level, tick, ticks and frames per
second, the pause, step and speed controls, a screenshot button and a
switch that starts and stops a frame dump (`openrac_frames.jsonl` in the
working directory). Below are six sections, each folded or open.
`OPENRAC_OVERLAY=frame,renderer,memory,mobys,game,shaders` names the ones
open at the start (`all`: every one; anything else, such as `1`: Frame).

### Frame

- The tick rate measured against the game's own (50 for PAL), and the
  frames shown per second.
- The frame time: average and worst of the last second, a plot of the last
  240 frames, and a plot of the game's own time per tick.
- Where the time goes, averaged over the last second:

  | Row | What is timed |
  |---|---|
  | game tick | the game's own code, the decompiled C, between two of its vertical blanks. Library replacements it calls (disc, sound, pad) count as the game's |
  | scene read from memory | the window reading the tick from game memory: camera, mobys and their poses, the 2D path's packets |
  | blend between ticks | moving the camera, mobys and poses part way from the last tick to this one, for a frame drawn between ticks |
  | render submission (CPU) | the renderer's passes issuing their OpenGL commands |
  | GPU | the same passes timed on the GPU with timer queries (`GL_TIME_ELAPSED`). "not measured" when the context has none. Results come back a few frames late |
  | present + overlay | the frame put in the window; the overlay itself |
  | swap and frame pacing | the buffer swap and whatever the frame pacing waits for after it |
  | wait for the next tick | the sleep until the next tick is due |

- How many frames are drawn per tick, the kind of the last one (`tick`,
  `between`, `held`, `picture`) and its blend alpha; whether frames are
  drawn between ticks; vsync; the display's refresh interval; the
  process's processor load.

### Renderer

- The OpenGL renderer, vendor and version as the context names them, and
  in red when the name is a software rasteriser's (llvmpipe, SwiftShader,
  ...): whether a GPU is drawing is the first thing to rule out when frames
  are slow.
- The last frame's draw calls, triangles, texture uploads (count and
  bytes), buffer uploads, program changes and framebuffer binds.
- A row per pass, in drawing order (the 2D before the world, sky, terrain,
  ties, shrubs, mobys, effects, hud): draw calls, triangles, CPU and GPU
  time, and a switch that stops the pass being drawn.
  Moby GPU time is split into `mobys opaque`, `mobys glow`, `mobys translucent`,
  `mobys effects` and `mobys metal`; the parent row reports CPU time without
  double-counting the nested GPU timings.
- Wireframe; the sizes of the window, the game's picture in it and the
  frame buffers; the GL textures alive and their size; the texture pool's
  entries; the shader programs in use; what the game sent for the 2D path.

The counts are taken where every renderer's GL calls pass, the function
table of `renderer/gl/gl.h` ([gl_stats.h](../../port/renderer/gl/gl_stats.h)), so
a new renderer is counted without doing anything. The overlay's own draws
are not counted. Texture sizes are what was asked of the driver (4 bytes a
pixel, a third more with mipmaps).

### Memory

- The host process: resident memory, the footprint the system charges
  (macOS), the peak.
- The game's 32 MB of main memory: how much holds anything but zero, and a
  map of it, 128 KB a cell: brighter with more in use, orange where it
  changed in the last half second. A click opens that address in the
  memory viewer.
- The game stack in use; a button that writes main memory to
  `ram_<tick>.bin` (as `OPENRAC_DUMP_RAM` does at a chosen frame).
- The memory viewer: 256 bytes from an address, as bytes with their text or
  as words with their float values; `follow` goes to the address the first
  word holds.

The game's own heaps are not shown: their headers are not identified yet.

### Mobys

The live mobys, nearest the hero first, within a radius or all of them:
address, class number and name, state, mode bits, animation sequence and
frame, position, distance and update function by name. The names are the
editor's ([extractor/moby_classes.tsv](../../extractor/moby_classes.tsv)), built
into the program.

- A click on a row selects the moby: a ring marks it in the picture and
  the inspector opens with its fields (collision sphere, position, state,
  scale, draw bytes, mode bits, lights, rotation, animation, update
  function, pvars, glow colour, class) and all of its 0x100 bytes as words
  and floats, with buttons to open it or its pvars in the memory viewer.
- "labels in the picture" names every listed moby where it stands.
- "click picks (mobys, ties, terrain)" selects live mobys, ties/shrubs and terrain by geometry.
  Developer > Moby picker also works with F3 hidden. Clicks over ImGui or outside the picture
  are ignored; there is no automatic camera-forward/centre-screen selection.

Selection shows a yellow box, triangle and hit marker; terrain boxes bound the primitive.
The bottom panel lists layer, model/name, instance, material, primitive, triangle, texture,
position and distance. Mobys add class/address and open the inspector. Selection follows the
interpolated pose and clears on disappearance, level change, empty clicks or Clear selection.
Copy details copies JSON.

`moby-picker.json` identifies selection without screenshots/dumps. While enabled it updates in
the working folder at most twice a second and immediately after selection changes. It records
schema version, enabled state, game, level, tick and a nullable hit: model/instance/material IDs,
class/address, texture, hit/object positions and world bounds. Check file time and process before
using it as live state. `OPENRAC_OVERLAY=picker` enables picking at startup.

Picking uses triangles and submitted joint palettes. It does not resolve texture alpha holes,
PVS-hidden primitives or shader displacement; particles/callback strips, including enhanced
water, are excluded. Acceleration builds on first click; disabled picking adds no pose capture.

`OPENRAC_OVERLAY=...,inspect` selects the hero and opens the inspector;
`labels` turns the labels on; `memview` opens the memory viewer.

### Game

The level, the tick, the game mode word, the hero's position and state, the
camera (position, forward, field of view, fog), pad 0 as the game reads it
(scripted input included), and the functions without C that were called,
with their counts. A fault in the game's code ends the program, so it is
not shown here: the crash handler's report is in the log.

"probes" lists the on/off `OPENRAC_*` switches the program has read so far
and turns them on and off while it runs: `OPENRAC_DEBUG`,
`OPENRAC_CAM_LOG`, `OPENRAC_PACING`, `OPENRAC_MOTION_LOG`, `OPENRAC_SHOT_BETWEEN`,
`OPENRAC_FPS`, `OPENRAC_HITCH`. A switch appears once the code that reads it has run.

### Shaders

Every shader program: its number, the files it was built from, whether it
linked, how often it was bound this frame, and what failed to compile or
link since the start.

`reload` reads a program's two files again and links them into the same
program, so the renderers holding it draw with the new code at once. The
shaders are built into the program (cmake/Window.cmake), so the files are
read from the source tree the build used, or from `OPENRAC_SHADER_DIR`
(a folder laid out as `port/`: `renderer/shaders/direct.frag`, ...). The
program is only touched once the new sources compile and link in a trial;
otherwise it stays as it was and the compiler's log is shown. Uniform
values are put back by name. A uniform whose location changed, because
uniforms were added or removed, is found again only by renderers that look
locations up each frame.

## Going anywhere

The tools that put a run where the bug is, without playing there. A game offers them through
`openrac_game_tools` and its front end ([game_host.h](../../port/game/common/include/openrac/game_host.h));
Going Commando has them all ([host/tools.c](../../port/game/rac2/host/tools.c)). Ratchet & Clank
has the level start (below) and its own words for the rest ([RAC1_PAL_TESTING.md](RAC1_PAL_TESTING.md)).
Frames count from control: the first tick of 30 in a row with the game in play.

```sh
OPENRAC_HIDDEN=1 OPENRAC_DIRECT=1 OPENRAC_PRESS=300:4000:10 OPENRAC_GIVE=all,bolts:500000 OPENRAC_INVINCIBLE=1 \
OPENRAC_TELEPORT=30:120:85:40 OPENRAC_SKIP_SCENES=1 OPENRAC_STATE_DUMP=state.json \
  port/build/release/openrac-rac2-ntsc --data <data> --levels <levels> --window --no-card \
  --skip-movies --level 4 --frames 4000
```

- **A level**: `--level N` with `OPENRAC_DIRECT`. Going Commando's numbers are its own: 0 to 20 and 22
  to 26 (and 30, not yet seen to run its own code); 21 and 27 to 29 do not exist. Its splash screen
  waits for a press, so the run needs one too (`OPENRAC_PRESS=300:4000:10`); the level starts 30
  ticks into the front end's state loop. With
  `OPENRAC_DEVELOPER=1`, F1 opens the developer menu with the same list, over the title and, in
  Going Commando, inside a level.
- **What the hero holds**: `OPENRAC_GIVE`. **Health**: `OPENRAC_INVINCIBLE`. **A place**:
  `OPENRAC_TELEPORT`. **Scenes**: `OPENRAC_SKIP_SCENES`. The overlay's Game section has buttons for
  the first three while the game runs.
- **The state at the end**: `OPENRAC_STATE_DUMP`: the level, the mode, the hero, what he holds and
  how far a walk came, as JSON, every 600 frames and at the end.
- **A path**: `OPENRAC_RECORD=FILE` writes the pad's changes and the hero's path (every 15 frames).
  `OPENRAC_REPLAY=FILE` plays the same pad at the same frames, which repeats where the run repeats
  (`OPENRAC_AUDIO_TICKED`). `OPENRAC_WALK=FILE` walks through the file's points instead, steering
  at each in turn, jumping twice, Cross held for the full height, when he stops getting nearer and giving a point up after 300 frames, so
  a path survives a change of timing; it steers once a window frame, however often the game reads
  its pad. A `w FRAMES` line after a point waits there that many frames with the stick left alone
  (a fight, a scene), however far the hero is pushed meanwhile. The file's format is at the top of
  [record.cpp](../../port/game/common/frontend/record.cpp); a walk needs only its `p` lines.
- **What stops the game**: `OPENRAC_STUCK=SECONDS[:FRAMES]` ends a run with a crash report, whose
  backtrace names the function, when no vertical blank comes for SECONDS, or FRAMES frames pass with
  no control and no new level. `OPENRAC_SOFT_FAULTS=1` keeps a run going past game memory that is not
  mapped: the page is opened for the tick, and the reach file counts the ticks per page and function.
  The reach file also counts calls to code addresses no function has.

`port/tools/regress/regress.py run --game rac2-ntsc --set rac2-tour` plays every level with those on
(walk, jump, wrench, fire, pause pages, map, quick select), and `regress.py report RUN --tsv FILE`
ranks what they met: what stopped a run first, then stubs, zero-filled calls, unknown calls and
unmapped accesses by routes and hits, each by function: the list for the backfill.

## Real rendered frames on a Linux machine with a GPU, no screen

The `display startup` log line reports headless, offscreen, hidden, windowed or borderless
fullscreen mode. For an SDL window it also reports the display and drawable size, keyboard focus,
and whether SDL reports it minimized or occluded at startup. The SDL Windows driver leaves
occlusion unknown.

A hidden run (`OPENRAC_HIDDEN=1`) draws real frames on a Linux box with an NVIDIA GPU, through the
logged-in desktop session's SDL Wayland (or Xwayland) driver: the log says `graphics: hardware
context through SDL's wayland driver` and `OpenGL 4.1.0 NVIDIA`. What makes the pictures show the
level, and not only the background, is **`--levels <levels>`** (the extracted levels, `Get the
levels ready`, or `python3 extractor/extract.py port <disc> assets/port/<game>/<ver>`): without it
the level is "no scenery for this game yet" and only the 2D path and the clear colour are drawn.
Measured on a GTX 1070 (2026-11-26, box1): a Veldin run to a quick-select ring takes about a minute.

```sh
env -i HOME=$HOME PATH=/usr/bin:/bin XDG_RUNTIME_DIR=/run/user/$(id -u) WAYLAND_DISPLAY=wayland-0 \
  DISPLAY=:1 XAUTHORITY=$(ls /run/user/$(id -u)/xauth_* | head -1) \
  OPENRAC_HIDDEN=1 SDL_AUDIODRIVER=dummy OPENRAC_SHOT=20:shots/s OPENRAC_SHOT_FROM=1500 \
  openrac-rac3-pal --data <data> --levels <levels> --skip-movies --window \
  --settings <scratch>.ini --cards <scratch card dir> --frames 2000
```

- A second X server (Xorg with the nvidia driver and a dummy screen) does **not** start while the
  desktop session holds the GPU: `Failed to acquire modesetting permission`. Use the session's
  display as above; the window is never shown.
- A card folder copied from a real save goes in as `<scratch>/BESCES-52456RATCHET/` (the folder
  the game makes), writable; the game writes to it.
- Up Your Arsenal: `OPENRAC_PRESS=420:40:4,450:4000:4,570:1000:4,660:4000:4` starts a New Game
  without a save from the boot screens (PAL, 50 ticks a second); `430:4000:4,560:4000:4` loads
  slot 1, and a Down (`540:40:4`) first loads slot 2. `OPENRAC_RAC3_HERO=FILE` also writes a
  `scene` line whenever the first flight's scene picker changes (see its row below).
- `montage` (ImageMagick) turns a run's shots into one contact sheet to read at a glance.

## Pause, single step, slow motion

The game calls the port once a tick, at its vertical blank. Paused, the
port does not return from that call: it draws the last tick again (frames
of kind `held`) and keeps reading the window's events, so the overlay
stays live. A step lets one tick through. Slow motion makes each tick last
2 to 16 times longer; with frames drawn between ticks (the `frame_rate`
setting other than `original`) the motion stays smooth.

The sound is not paused: it is rendered on the audio thread, so a held
note goes on.

## The frame dump

For a summary of a stretch of play that can be pasted whole, record a
performance capture instead (Ctrl+F3, the drawer's Developer tools:
[PERFORMANCE_CAPTURE.md](PERFORMANCE_CAPTURE.md)); it writes this dump
beside its report.

`--debug-dump FILE`, or `OPENRAC_DEBUG_DUMP=FILE`, writes one JSON object
per line for every frame, with or without a window. Without a window a
frame is a tick and only the game's time and the wait are measured.

```json
{"frame":1299,"tick":1299,"kind":"tick","alpha":1.000,"t":26.770880,"frame_ms":19.994,
 "game_ms":0.309,"gpu_ms":1.801,"draw_calls":2069,"triangles":1122234,"texture_uploads":1,
 "texture_upload_bytes":49152,"buffer_upload_bytes":45600,"program_binds":4,"framebuffer_binds":17,
 "sections":[{"name":"scene","depth":0,"cpu_ms":0.738,"draw_calls":0,"triangles":0},
             {"name":"render","depth":0,"cpu_ms":3.685,"draw_calls":2069,"triangles":1122234},
             {"name":"terrain","depth":1,"cpu_ms":1.450,"gpu_ms":0.438,"draw_calls":1320,"triangles":25748}],
 "gauges":{"mobys":291,"mobys_drawn":288,"ui_quads":2,"effect_quads":81,"packet_bytes":16880,"level":0}}
```

| Key | |
|---|---|
| `frame` | counts every frame measured, from 0 |
| `tick` | the window's frame counter when the frame was drawn, the one `OPENRAC_SHOT` and `OPENRAC_PRESS` count in; without a window, the tick |
| `kind` | `tick`: a tick's own picture. `between`: drawn between two ticks. `held`: the last tick again, paused. `picture`: a full-screen picture the game shows itself (a movie's frame, a boot still) |
| `alpha` | how far the scene is from the last tick's to this tick's (1: this tick's) |
| `t` | seconds since the first frame measured |
| `frame_ms` | from this frame's start to the next one's |
| `game_ms` | the game's own code since the last tick; on `tick` frames only |
| `gpu_ms` | the sum of the sections timed on the GPU, or `null` when none was (no window, no timer queries, or the result did not come back within 16 frames) |
| `draw_calls` ... `framebuffer_binds` | the frame's counters ([stats.h](../../port/common/stats.h)) |
| `sections` | the timed parts in order, `depth` 0 at the top: `scene`, `prepare`, `render` (its passes at depth 1, each with `gpu_ms` when timed, and on Vulkan `gpu_fragments`, its fragment shader runs, when its pass was split out), `present`, `overlay`, `swap`, `wait` |
| `gauges` | values of the tick by name: live and drawn mobys, native 2D quads, effect quads, the 2D path's bytes, the level |

A frame is written once its GPU times are back, so the file runs up to 16
frames behind; everything held is written when the program ends.

A scripted session that shows the overlay, pauses, steps one tick and goes
on, with pictures of the window:

```sh
OPENRAC_KEYS="1000:F3,1160:F5,1161+20:F6,1162+20:F5" OPENRAC_OVERLAY_SHOT=100:shots/w_ ...
```

For a performance check: run a fixed number of frames with `--frames N`
and scripted input, then read `frame_ms` and the sections' times, for
example the 99th percentile of `frame_ms` over the `tick` frames of a
level, or the sum of `draw_calls` per pass.

## Measuring from code

[common/stats.h](../../port/common/stats.h) is what the overlay and the dump
read, and any code of the port may use it:

```cpp
stats::count(stats::Counter::DrawCalls);        // a counter of the frame: always on, one add
{ stats::Scope s("mobys", stats::kGpu); ... }   // a timed section; kGpu: timed on the GPU too
stats::lap("scene");                            // a top-level section since the last one ended
stats::gauge("ui quads", quads.size());         // a value of the frame, by name
static const bool& log_it = stats::probe("OPENRAC_MY_LOG", "what it logs");  // a switch the overlay lists
```

Sections, gauges and the frame history are kept only while the overlay is
shown or a dump is open; otherwise each costs the test of one bool. The
section tree follows OpenGOAL's frame profiler.

## Vulkan crash diagnostics

Crash reports retain recent Vulkan diagnostics even when Detailed logs is off. They include
device and swapchain details, failed Vulkan operations, validation messages when the layer is
enabled, and frame and graph breadcrumbs. A render failure that stops gameplay also writes a
crash report. Detailed logs or `OPENRAC_LOG=verbose` shows the extra context in the session log.

The recent activity section keeps up to 64 events each for the main and render threads. For a
crash during an intro skip, it can show the movie fade, the return to the game, and which Vulkan
fence wait, image acquisition, submission or presentation call was in progress.

After `VK_ERROR_DEVICE_LOST`, OpenRAC asks drivers that support `VK_EXT_device_fault` for a
fault description, fault addresses and vendor codes. The crash report records whatever the driver
returns, including whether the query was unavailable, failed or returned partial details. An
address record can distinguish an invalid GPU read, write or instruction fetch. A successful
query may still return no cause, for example a driver description of "No fault detected" with
zero address or vendor records.

OpenRAC records GPU progress at render-graph pass and command-buffer boundaries on drivers with
AMD buffer markers or NVIDIA diagnostic checkpoints. After device loss, the report lists recent
markers with their recording numbers and command buffers, the current recording, and the last frame
recording accepted by the queue. A marker may come from an earlier submission than the one reporting
the error. AMD markers are listed in reverse CPU recording order, which can differ from GPU
execution order. Offscreen presentation copies and copies to the swapchain have distinct labels.
Passes can overlap on the GPU, so a marker narrows the search but does not identify the faulting
instruction. Change **Graphics → Diagnostics → GPU breadcrumbs**
and restart the game to apply it. The `OPENRAC_GPU_BREADCRUMBS` environment variable overrides
the saved setting when set.

## Environment variables: the debugging tools

Every variable on this page has a row in the port's table of them,
[port/common/env.cpp](../../port/common/env.cpp) (read through `env.h`), with its kind and what
holds when it is unset. The port's `env` test fails when this page and the table do not name the
same variables, so a new variable gets a row in both.

| Variable | Value | What it does | Read in |
| --- | --- | --- | --- |
| `OPENRAC_OVERLAY` | `1`, or a list of `frame`, `renderer`, `memory`, `mobys`, `game`, `shaders`, `all`, `inspect`, `labels`, `memview`, `wireframe`, `picker`, `meat-proxy-review` | Shows the overlay from the start (`0`: off). Section names open those sections. `inspect` selects the hero and opens the moby inspector, `labels` names the mobys, `memview` opens the memory viewer, `wireframe` draws in lines, and `picker` enables click selection and its JSON report. With developer mode, `meat-proxy-review` opens the independent review window. Used alone, it keeps the F3 overlay closed. | `port/game/common/debug_overlay.cpp` |
| `OPENRAC_OVERLAY_SHOT` | `N:PREFIX` | With the overlay shown: every `N` ticks, the window with the overlay and without notification cards to `PREFIX<tick>.png`, from `OPENRAC_SHOT_FROM` on; while paused one more, `PREFIX<tick>_held.png`. (`OPENRAC_SHOT` writes the game's frame without the overlay.) | `port/game/common/debug_overlay.cpp` |
| `OPENRAC_KEYS` | `FRAME[+HELD]:KEY,...` | Keys and clicks by script, put in the window's event queue at those window frames, as `OPENRAC_PRESS` presses pad buttons. `KEY` is SDL's name of a key (`F3`, `F5`, `Return`) or `click@X,Y`, a left click at that place of the window (in the window's own units, not pixels), or `text@TEXT`, TEXT typed (up to the next comma) as the keyboard types it while a game's text entry is up. `+HELD`: that many pictures later while the game is paused at `FRAME`, where frames do not count. An event is read on the frame after it was put. | `port/game/common/debug_overlay.cpp` |
| `OPENRAC_LAUNCHER_PID` | a process id | Set by the launcher with `OPENRAC_SESSION`. When the player quits, the game lets that process take the focus (Windows, macOS). | `port/platform/launcher_session.cpp` |
| `OPENRAC_LAUNCHER_VERSION` | text | Set by the launcher for bake tasks; records the running launcher's version in probe logs. Unset CLI runs report unknown. | `port/enhanced/tools/baker/pipeline/pipeline_events.cpp` |
| `OPENRAC_SESSION` | `ID:PROTOCOL` | Set by the launcher for a play. The game writes `openrac-session: shown ID` once its window shows frames and `openrac-session: leaving ID` when the player quits, and plays the logo intro ([LAUNCHER_SESSION.md](LAUNCHER_SESSION.md)). | `port/platform/launcher_session.cpp` |
| `OPENRAC_MENU` | a tab's name | The menu open on that tab from the start (`graphics`, `enhanced`, `game`, `controls`, `developer`), for screenshots of it. | `port/game/common/debug_overlay.cpp` |
| `OPENRAC_DRAWER` | any (set) | The menu in the drawer, as on Android, in place of the desktop's bar of tabs. | `port/game/common/debug/touch.cpp` |
| `OPENRAC_GL_API` | `es`, `desktop`, `vulkan` | Selects OpenGL ES 3.2, desktop OpenGL 4.1, or the Vulkan renderer. Vulkan uses MoltenVK on macOS and iOS, where the launcher labels it Metal. The legacy `metal` value selects Vulkan. A failed Vulkan start falls back to OpenGL where available. | `port/platform/window.cpp` |
| `OPENRAC_HDR` | `off`, `on` | HDR for this run, over the settings file's `hdr` ([HDR.md](HDR.md)). | `port/game/common/main.cpp` |
| `OPENRAC_HDR_FRAME` | `1` | Vulkan: draws the HDR float frame without an HDR screen and logs how much is above white, to compare with the normal frame ([HDR.md](HDR.md)). | `port/game/common/frontend/scene_frame.cpp` |
| `OPENRAC_VULKAN_VALIDATION` | `1` | With `OPENRAC_GL_API=vulkan`: Khronos' validation layer, where it is installed, its messages in the log. On macOS it needs a Vulkan loader (Homebrew's `vulkan-loader` and `vulkan-validationlayers`, with `VK_LAYER_PATH` set), which is then opened in place of the bundle's MoltenVK. | `port/renderer/vulkan/vkgl.cpp`, `port/platform/window.cpp` |
| `OPENRAC_RENDER_GRAPH_DUMP` | `1` | Logs one frame-wide Vulkan dependency and resource-lifetime dump at the first presented frame with declared renderer work (skips presentation-only startup frames). Includes declared subgraphs, nested callback completions and conservative boundaries for intervening native work. Diagnostic only: it does not change barriers, scheduling or GPU allocations. | `port/renderer/vulkan/diagnostics/frame_capture.cpp` |
| `OPENRAC_VULKAN_PIPELINE_CACHE` | path, or `0` / `off` / `none` | With `OPENRAC_GL_API=vulkan`: where graphics pipelines are cached to disk between runs; defaults to `.cache/openrac/vulkan_pipelines_<vendor>_<device>_<key>.bin` (or macOS / Android equivalent), `<key>` naming the code that makes the pipelines so that a changed build starts afresh and removes the older files. `0`, `off` or `none` turns caching off. A file that is not one whole save (cut short, mixed from two programs, or of an older format) is logged and dropped, and the next save replaces it. Beside it, `<file>.manifest` lists the pipelines made, which the next run makes again ahead on a worker thread (`pipeline-prewarm`), and `<file>.spirv` what glslang made, so a warm start compiles nothing (`spirv-disk-cache`, [RENDER_PERF.md](RENDER_PERF.md)); with caching off there is neither. | `port/renderer/vulkan/context/vkgl_device.cpp`, `pipeline_cache_file.cpp` |
| `OPENRAC_VULKAN_LIBRARY` | path | macOS: the Vulkan library to open (a loader or MoltenVK) in place of the one the application bundle carries. | `port/platform/window.cpp` |
| `OPENRAC_GL_HIDE_EXTENSIONS` | `NAME,...` | The renderer acts as if the driver lacked these GL extensions, to try the fallbacks a phone's driver needs on one that has them (`GL_NV_shader_noperspective_interpolation`, `GL_EXT_clip_cull_distance`). Hide `GL_ARB_clip_control` on desktop OpenGL or `GL_EXT_clip_control` on OpenGL ES to select Normal depth. The desktop override also hides OpenGL 4.5's core clip control. Hide `GL_ARB_texture_compression_bptc` to get ASTC instead of BC7 for a pack's KTX2; also hide `GL_KHR_texture_compression_astc_ldr` to get RGBA8. | `port/renderer/gl/gl.cpp` |
| `OPENRAC_GL_PROGRAM_CACHE` | path, or `0` / `off` / `none` | OpenGL and OpenGL ES: where the driver's compiled programs (`glGetProgramBinary`) are kept between runs; defaults to `.cache/openrac/gl_programs` (or the macOS / Android cache folder), a folder per driver and a file per program. A program built again from the same sources in a later run is loaded from its binary instead of compiled; at a level's load, the program the last level let go of is used again as it is. A binary the driver refuses, or a file that is not one whole save, is dropped and the program compiled again; files unused for 30 days go. `0`, `off` or `none` keeps no binaries, in memory or on disk. | `port/renderer/gl/program_cache.cpp` |
| `OPENRAC_HIDE_PASSES` | `NAME,...` | The renderer's passes of those names are not drawn: the names of the Renderer section's rows (`sky`, `terrain`, `ties`, `shrubs`, `mobys`, `effects`, `hud`). | `port/game/common/debug_overlay.cpp` |
| `OPENRAC_HIDE_PASSES_EVERY` | `N` | `OPENRAC_HIDE_PASSES` hides its passes only in every other block of N frames, so one run shoots a place with and without them (`port/tools/regress/survey.py`). | `port/game/common/debug_overlay.cpp` |
| `OPENRAC_DEBUG_DUMP` | `FILE` | The frame dump, as `--debug-dump FILE`. | `port/game/common/main.cpp` |
| `OPENRAC_PAUSE_AT` | `TICK[:FRAMES]` | Pauses the game at that window frame; with `FRAMES`, goes on by itself after that many held pictures. | `port/game/common/debug_overlay.cpp` |
| `OPENRAC_PERF_CAPTURE` | `FRAME:SECONDS[:FILE]`, `FRAME:sweep[:FILE]` | A performance capture by script: from that window frame, that many seconds (`sweep`: the graphics settings sweep); the report to `FILE` and the frames beside it as `.jsonl`, else both zipped in `perf/perf_<game>_<time>.zip`. See [PERFORMANCE_CAPTURE.md](PERFORMANCE_CAPTURE.md). | `port/game/common/debug/capture.cpp` |
| `OPENRAC_TIME_SCALE` | `X` (1/64 to 1) | The game's speed from the start: `0.25` is quarter speed. | `port/game/common/debug_overlay.cpp` |
| `OPENRAC_SCROLLING_SHADOWS` | any (set; unset for default) | Experimental Vulkan toroidal static shadow caches for all four sun cascades, with compute depth composition. | `port/scene/level_shadows.cpp` |
| `OPENRAC_SERVER_CATALOG` | versioned ASCII | The launcher's approved game servers, TLS public keys and policy hashes. See [catalog format](../../port/game/rac3-pal/docs/MP_PROTOCOL.md#launcher-catalog). Leave unset to use only the configured hub or legacy endpoint. | `port/game/rac3-pal/host/mp_cities.c` |
| `OPENRAC_SERVER_STATUS` | versioned ASCII | What the launcher last heard from the catalog's servers, shown before the game has asked them itself: whether each is locked and its connection time. Refused, with the catalog, when it names other servers than `OPENRAC_SERVER_CATALOG`. | `port/game/rac3-pal/host/mp_cities.c` |
| `OPENRAC_SERVER` | `HOST[:PORT]` | The OpenRAC hub (the OpenRAC/Server repository) Up Your Arsenal's online play logs in at and takes its city list (the game servers) from; `hub.openrac.dev:7177` when unset (the launcher sets it). A standalone game server named here (no hub) is played on directly, without accounts. | `port/game/rac3-pal/host/mp_link.c` |
| `OPENRAC_PLAIN_SERVER` | `host:port` | Allow legacy clear text only for this exact private endpoint, using a lower-case hostname or bracketed IPv6. This exposes logins on the network. The launcher uses the same exception. Unset by default. | `port/game/common/net/transport.c` |
| `OPENRAC_SHADER_DIR` | folder | Where a shader reload reads the files, laid out as `port/`; the build's source tree when unset. | `port/game/common/debug/shaders.cpp` |
| `OPENRAC_SHADER_PACKAGE_STRICT` | `1` | Requires shipped Vulkan shader variants and refuses runtime compilation, including when a writable cache has the program. | `port/renderer/vulkan/pipelines/shader_compiler.cpp` |
| `OPENRAC_SHADER_RELOAD` | `TICK` | Reloads every shader program at that window frame, with the result in the log. | `port/game/common/debug_overlay.cpp` |
| `OPENRAC_SCRIPT_BUDGET_MS` | `MS` (a positive number) | The time a script mod may run each time the game calls into it (a hook, a callback, its first run), not counting the game's own code it calls on to; over it, the mod stops ([MODS.md](MODS.md), section 11). Default 2. | `port/game/common/mod_scripts.cpp` |

## Environment variables: the probes

These variables are read by `openrac-<game>` at run time. Unless said otherwise, a variable is on when it is set to anything (including the empty string); the value is not looked at.

### Running and scripting a session

| Variable | Value | What it does | Read in |
| --- | --- | --- | --- |
| `OPENRAC_DATA` | folder path | The extracted data folder, used when `--data` is not given. Without either, the program prints usage and stops. | `port/game/common/program/options.cpp` |
| `OPENRAC_GAMES_ROOT` | folder path | The folder the installed games sit in (`<game>/data` each), for the mods' `game_data_dir` (interface 1.33). Without it, the folder beside `--data` (`<install>/active`), when `--data` is laid out as the launcher lays it out. | `port/game/common/program/options.cpp` |
| `OPENRAC_DIRECT` | any (set) | RAC1 PAL and NTSC skip the startup memory card notice. With `--level N`, direct launch also goes straight into level N from the title world, as the save page's "continue without saving" starts a new game. | `port/game/rac1/host/boot.c` |
| `OPENRAC_PRESS` | `FRAME:MASK:FRAMES[:LX:LY[:RX:RY]],...` | Holds pad buttons on port 0 for scripted runs. `FRAME` is the window frame to start at (world, 2D and movie frames all count), `MASK` is hexadecimal in the pad's own bit values (0x4000 cross, 0x8 start), `FRAMES` the number of frames (default 5). The optional sticks are 0-255, 128 centred, 0 left or up; left stick `LX:LY`, right stick `RX:RY`. | `port/game/common/frontend/input.cpp` |
| `OPENRAC_PRESS2` | `FRAME:MASK:FRAMES,...` | Holds pad buttons on port 1 (a second local player, Up Your Arsenal's split screen) for scripted runs, as `OPENRAC_PRESS`'s plain windows on port 0. | `port/game/common/frontend/input.cpp` |
| `OPENRAC_WRITE` | `FRAME:ADDRESS:VALUE[:FRAMES],...` | Writes a 32-bit word into the game's memory at each vertical blank from `FRAME` for `FRAMES` blanks (default 1). `ADDRESS` and `VALUE` are hexadecimal; `FRAME` and `FRAMES` decimal. | `port/game/common/program/vsync.cpp` |
| `OPENRAC_GIVE` | `WHAT[@FRAME],...` | Gives the hero `all`, `weapons`, `gadgets`, `bolts:N` or an item's number, once, `FRAME` frames after control (default 0). Needs a game with `openrac_game_tools`. In Going Commando, giving the Heli-Pack also puts Clank on Ratchet's back, as Endako does. | `port/game/common/program/tools.cpp` |
| `OPENRAC_SIGNER` | text | The launcher's login pipe or app-private socket for online play. |
| `OPENRAC_IDENTITY_KEY` | text | This installation's key for co-op bans, set by the launcher (`openrac_api.identity_key`). |
| `OPENRAC_INPUT_LATENCY` | `1` or an SDL gamepad button name (`leftstick`, `dpdown`, ...) | A virtual gamepad presses the button (L3 for `1`) for 120 ms at random moments; the log gets, for each press, the time until the game's pad read on port 0 first sees it and until the first two frames of that tick or later are shown. Input latency measured, not felt. | `port/game/common/frontend/input_latency.cpp` |
| `OPENRAC_INVINCIBLE` | `1` | The hero is put back at full health each tick. Needs a game with `openrac_game_tools`. | `port/game/common/program/tools.cpp` |
| `OPENRAC_TELEPORT` | `FRAME:X:Y:Z,...` | Puts the hero there, held 10 frames, from `FRAME` frames after control. Needs a game with `openrac_game_tools`. | `port/game/common/program/tools.cpp` |
| `OPENRAC_SKIP_SCENES` | `1` | In-game scenes end by the game's own skip as soon as they can. Needs a game with `openrac_game_tools`. | `port/game/common/program/tools.cpp` |
| `OPENRAC_STATE_DUMP` | `FILE` | The game's state as JSON, written every 600 frames and at the end: level, mode, hero, what he holds, a walk's progress. | `port/game/common/program/tools.cpp` |
| `OPENRAC_STUCK` | `SECONDS[:FRAMES]` | Ends the run with a crash report when no vertical blank comes for `SECONDS`, or when `FRAMES` window frames pass with no control and no new level (exit code 4 for the first). | `port/game/common/program/tools.cpp` |
| `OPENRAC_SOFT_FAULTS` | `1` | An access to game memory that is not mapped opens the page for the tick instead of ending the program, and `OPENRAC_REACH`'s file counts it by page and function. POSIX. | `port/runtime/crash.cpp` |
| `OPENRAC_RECORD` | `FILE` | Writes the run's pad and the hero's path ([record.cpp](../../port/game/common/frontend/record.cpp)). | `port/game/common/frontend/record.cpp` |
| `OPENRAC_REPLAY` | `FILE` | Plays the pad of a file `OPENRAC_RECORD` wrote, at the same frames. | `port/game/common/frontend/record.cpp` |
| `OPENRAC_CLOCK` | `YYYY-MM-DD hh:mm:ss` | The time the game's clock (`sceCdReadClock`) reads, in place of the host's. Runs with `OPENRAC_RECORD` or `OPENRAC_REPLAY` read 2000-01-01 00:00:00 unless this is set, so two runs of the same pad hold the same memory (rac2 stamps `g_saveClock`, 0x1A7360, at each level load). | `port/game/common/lib/cdvd.c` |
| `OPENRAC_WALK` | `FILE` | The hero walks through the `p` points of such a file, steering the left stick. | `port/game/common/frontend/record.cpp` |
| `OPENRAC_HIDDEN` | any (set) | With `--window`: the window is made and drawn as always but never shown, so scripted runs open nothing on the screen and several can run at once. Screenshots still work. Without `--window` the game has no pad, terrain collision or disc movies, so it cannot be played by script. | `port/game/common/frontend.cpp` |
| `OPENRAC_NO_RENDER` | any (set) | No frame is drawn or presented, and no mobys are posed for one: the game's tick, the network and the scripted pad (`OPENRAC_PRESS`, counted in window frames) run as always, with no renderer cost. The display list is still walked, so `OPENRAC_DRAW_COVERAGE` and `OPENRAC_LIST_STREAM` work. For the extra clients of a many-player online test; screenshots and the HUD do not exist in such a client, so keep one or two rendering clients for them. | `port/game/common/frontend/interpolation.cpp` (`draw_kept`), `port/game/common/frontend/frame.cpp` (`frame`) |
| `OPENRAC_SOFTWARE_GL` | any (set) | Runs on a software OpenGL rasteriser instead of refusing it. Such a renderer shows a level at a few frames a second, which looks like a broken port, so without this the game stops with a message. | `port/game/common/frontend.cpp` |
| `OPENRAC_ASR_QUALITY` | `quality`, `balanced` or `performance` | Arm ASR's shader quality mode (`FFXM_FSR2_SHADER_QUALITY_MODE_*`); unset is `quality` everywhere: `balanced` saves about 0.4 ms a frame on an Adreno 830 but leaves a fine checker on edges and in the sky, and `performance` a two-pixel grid. | `port/enhanced/asr/asr_context.cpp` |
| `OPENRAC_AUDIO_BUFFER_MS` | milliseconds, `0` to `200` | How much sound is mixed ahead of the device, on a mixer thread of the output's own (`platform/audio.h`); `20` on Windows, Linux and macOS, `0` on Android. The device's requests (every 10 ms on Windows) are then answered from what is ready, so a mix that waits for the game's lock or for the processor no longer leaves a gap; the sound is heard that much later, and the game reads it back as it is heard (`openrac_sound_set_unheard`), so nothing the game does with it changes. `0` mixes on each request, as before. Gaps the device still got are logged as `audio: ... ms of silence` (at most every 10 s) and are the `audio short frames` gauge of a performance capture, beside `audio mix ms` and `audio request gap ms`. | `port/game/common/program/sound.cpp` |
| `OPENRAC_AUDIO_DUMP` | file | The output's mix, as the device gets it, written to a WAV file (48 kHz, 16 bits, stereo): clipping, levels and pitch can then be measured. Needs a real device, or SDL's dummy one. The header's sizes are written at exit; a killed run leaves them 0, with the samples there. | `port/game/common/program/sound.cpp` |
| `OPENRAC_AUDIO_REVERB` | flag (on) | The reverb the game sets for its tones (`snd_SetReverbEx`, `snd_AutoReverb`); `0` leaves it out, for comparison. | `port/game/common/lib/sound_engine.cpp` |
| `OPENRAC_AUDIO_STATS` | flag | The sound mix's levels every 10 s of sound, in the log: peak and RMS of the float mix before the limiter, the share of frames the limiter turned down and its lowest gain, the most voices and streams sounding at once. Works in a muted run (SDL's dummy device, or `OPENRAC_AUDIO_TICKED`). | `port/game/common/lib/sound_engine.cpp` |
| `OPENRAC_AUDIO_TICKED` | any (set) | No sound device: the game's sounds advance by one tick's samples each tick (rendered and dropped) and streams are read when they start, so what the game gets back from the sound engine lands on the same tick however fast the run goes, and `port/tools/regress`'s runs repeat. | `port/game/common/main.cpp` |
| `OPENRAC_VOICE_TONE` | any (set) | Voice chat sends a 440 Hz tone in place of the microphone, which is not opened and whose permission is not asked for. Several clients on one computer can then talk at once: for tests of push to talk ([MULTIPLAYER_UI.md](MULTIPLAYER_UI.md#9-trying-a-change)). | `port/voice/session.cpp` |
| `OPENRAC_BLACK_CLEAR` | any (set) | The world's picture is cleared to black, not the level's background, as the PS2 model's empty memory starts. For `regress.py oracle`. | `port/game/common/frontend/scene_frame.cpp` |
| `OPENRAC_CONTROL_FRAMES` | `N` (decimal) | The run ends `N` window frames after the player gets control (a route's length in `port/tools/regress`). Unset means never. | `port/game/common/frontend/frame.cpp` |
| `OPENRAC_DEBUG_MENU` | `N` (decimal frame) | Opens the developer menu by script at window frame `N` (or later), if the menu is available: `OPENRAC_DEVELOPER` on, and the boot program (title and main menu) loaded. Unset means never. | `port/game/common/debug_menu.cpp` |
| `OPENRAC_MEAT_PROXY_REVIEW` | path | JSON queue for the Meat Proxy Review window. Defaults to `meat-proxy-review.json` in the system temp folder. | `port/game/common/debug/review_queue.cpp` |
| `OPENRAC_DEVELOPER` | `1` | Turns the launcher's developer mode on. The value matters: unset, empty or `0` is off; anything else is on. Without it the menus are the game's own. | `port/game/common/debug_menu.cpp` |

### Screenshots and dumps

| Variable | Value | What it does | Read in |
| --- | --- | --- | --- |
| `OPENRAC_SHOT` | `EVERY:PATH` | Writes a PNG of each window frame whose number is a multiple of `EVERY` (a positive decimal) to `PATH<frame>.png`; `PATH` is the text after the first colon, so it is a prefix. Without a colon, or with `EVERY` of 0, nothing is written. Only ticks' own frames are written unless `OPENRAC_SHOT_BETWEEN` is set. | `port/game/common/frontend.cpp` |
| `OPENRAC_SHOT_BETWEEN` | any (set) | Also writes the frames drawn between ticks, as `PATH<frame>_b<n>.png`. Needs `OPENRAC_SHOT`, a frame rate above Original and a run in real time: with `OPENRAC_UNCAPPED` or `OPENRAC_NO_BLEND` there is one frame a tick, none between, and the log says so. | `port/game/common/frontend/interpolation.cpp` |
| `OPENRAC_SHOT_FROM` | `FRAME` (decimal) | No tick-path shots before that frame. Default 0. | `port/game/common/frontend.cpp` |
| `OPENRAC_DUMP_SNAPSHOT` | `FILE.png` | Writes the frame as read back for the game's own screen capture (the snapshot the game requests) to that PNG. | `port/game/common/frontend/images.cpp` |
| `OPENRAC_DUMP_RAM` | `FRAME` (decimal) | At that frame, writes the game's 32 MB of main memory to `ram_FRAME.bin` in the working directory. | `port/game/common/frontend.cpp` |
| `OPENRAC_DUMP_VIF` | `FILE` | Writes the VIF data collected from the frame's display list (the 2D path's DMA chain) to that file, each time the chain is followed. | `port/game/common/frontend/frame.cpp` |
| `OPENRAC_LIST_STREAM` | `FILE` | Appends every tick's display list (the same VIF data as `OPENRAC_DUMP_VIF`) to one file, with the tick and level, for the PS2 model `openrac-gsref` ([RENDER_ORACLE.md](RENDER_ORACLE.md)). Works with `OPENRAC_NO_RENDER`. | `port/game/common/frontend/list_stream.cpp` |
| `OPENRAC_DUMP_TEXTURE` | `BLOCK` (hexadecimal) | Each conversion of a texture whose `TBP0` is that block is written to the working directory as `texture_<block>_<n>.ppm` (RGB) and `.pgm` (alpha). | `port/renderer/textures/texture_pool.cpp` |
| `OPENRAC_DUMP_TEXTURES` | `DIR` | Every texture, the levels' and the 2D layer's, written once to that folder as `<hash>.png`, the names a texture pack uses, sorted into `Interface/` (the 2D layer), `Planets/<planet>/` and `Shared/` ([TEXTURE_PACKS.md](TEXTURE_PACKS.md)). | `port/game/common/main.cpp` |
| `OPENRAC_PCSX2_TEXTURE_PACK` | `DIR` | The external PCSX2 `replacements` folder selected in the launcher, used when texture packs are enabled. | `port/game/common/main.cpp` |
| `OPENRAC_DRAW_COVERAGE` | `FILE` | Writes to a JSON file what the game asked to draw and the port did not draw, per level ([REGRESSION.md](REGRESSION.md), What a run drew). | `port/game/common/frontend/draw_coverage.cpp` |
| `OPENRAC_DUMP_DRAWS` | `N` or `N-M` (decimal) | Turns on the logging of the 2D path's draws for ticks `N` to `M` (or only `N`); recorded rectangles with a depth of their own log as `recorded fill`. | `port/game/common/frontend/frame.cpp` |

### Logs and traces

| Variable | Value | What it does | Read in |
| --- | --- | --- | --- |
| `OPENRAC_LOG` | `verbose`, `debug` | `verbose`: the detailed log a player can turn on (the launcher's Detailed logs; `verbose_log = 1` in the settings): level program loads, the first pad's changes, the callers of functions with no C, repeated calls to unknown code addresses. `debug`: everything, each frame's DMA chains and texture uploads too. Unset: info. | `port/common/log.cpp` |
| `OPENRAC_CRASH_TEST` | `KIND:FRAME` | For testing the crash report only: stops the program on purpose at that frame. `segv` (game memory that is not mapped), `host` (a host address), `abort`, `fpe`, `fatal` (`log::fatal`), `trap` (the game's trap). The report goes to `<data>/crashes/` (port/common/crash.h). | `port/game/common/program/vsync.cpp` |
| `OPENRAC_TRACE` | `FILE` | Writes one JSON line per tick to that file for `port/tools/regress` ([REGRESSION.md](REGRESSION.md)): the window frame, the frames since control, the level, the game mode, the camera, the hero's position, rotation and state, the live mobys and the layers the game drew. | `port/game/common/frontend/frame.cpp` |
| `OPENRAC_REACH` | `FILE` | Writes the functions without C (and the zero-filled calls) the run reached, with their calls, to that file at exit and every 600 frames, so a run that crashes still leaves most of it (`port/tools/regress reach`). | `port/game/common/program/vsync.cpp` |
| `OPENRAC_DEBUG` | any (set) | Every 100th frame, logs the game's state: level, camera, mobys, layers drawn, menu and pad words, fog, load stage, for bring-up. Also gates `OPENRAC_FX_DUMP`. | `port/game/common/frontend/frame.cpp` |
| `OPENRAC_FX_DUMP` | `FRAME` (decimal) | Only read inside the `OPENRAC_DEBUG` report (so every 100th frame): for frames from `FRAME` up to `FRAME`+99, logs each effect quad. | `port/game/common/frontend.cpp` |
| `OPENRAC_MOBY_LOG` | `N[:RADIUS]` | Every `N` ticks (`N` > 0), logs the mobys within `RADIUS` game units of the hero (default 20): class, address, state, mode bits, animation, position, distance, collision radius and update function. | `port/game/common/frontend/frame.cpp` |
| `OPENRAC_FRAME_LOG` | `FROM-TO` or `N` (decimal) | For ticks in that range, logs what each drew: draw flags, camera, 2D bytes, quad, effect and moby counts. | `port/game/common/frontend/frame.cpp` |
| `OPENRAC_FUR_VIEW` | `0` (default) to `3` | With enhanced rendering on, starts with a Ratchet fur diagnostic: 1 the coverage mask, 2 the groom directions, 3 the detail normals (the drawer's Enhanced graphics > Diagnostics > Ratchet fur view). | `port/game/common/main.cpp` |
| `OPENRAC_CAM_LOG` | any (set) | Each drawn frame, logs the camera position, forward and up vectors. | `port/game/common/frontend/frame.cpp` |
| `OPENRAC_SCENERY_LOG` | any (set) | Every 100 ticks, logs what Going Commando's culls leave out of the scenery: the occlusion mask's bits for the camera's cell, how many ties and shrubs are left out (their hidden bits, the mask, their draw distances at most the level's caps), how many terrain fragments are drawn, the caps read and the Draw distance setting. Once a level, without it, the log says where the visibility comes from and the caps. | `port/game/common/frontend/frame.cpp` |
| `OPENRAC_PACING` | any (set) | Each frame shown, logs when (ms), how far between ticks it is (alpha), whether it is a tick or in-between frame, the refresh interval and the draw cost. | `port/game/common/frontend/interpolation.cpp` |
| `OPENRAC_MOTION_LOG` | any (set) | Each frame drawn, a `motion tick` line: the tick it is drawn from, how far between ticks (alpha), tick or between frame, the time since the frame before (`dt`), its cost and the tick's length; then the eye, the moby that moved farthest into the tick (the ship in a flight) with how many mobys were drawn where the tick left them, the sky's shells, and the effect quads (how many carry an id and had one in the last tick, and the largest): each drawn part way (`blend`) or where the tick left it (`snap`) and why (`near`: within a step; `pace`: farther but at the tick before's pace; `off-pace`, `no-pace`, `cut`, `new`, `no-id`), its move in the tick and where it is drawn. Each tick, a `work` line too: the game's work for it, how late it reached the vertical blank, and how many frames were drawn before the next one, or where they stopped (`render pending`, `display past the limit` with the times, `would be late`, `not wanted`). Drawn places that repeat or jump show stepping; long `dt` with small `work` and `cost`, a pacing hold. In a hidden run add `OPENRAC_FOCUSED_PACING`, or the background throttle holds each frame to the tick. | `port/game/common/frontend/interpolation.cpp`, `port/game/common/program/vsync.cpp` |
| `OPENRAC_FOCUSED_PACING` | any (set) | The frames are paced as a focused window's even while another window has the focus or the window is hidden: no hold to the game's tick after each swap (the background throttle). For measuring the frame rate a player gets in an `OPENRAC_HIDDEN` run, whose window is never focused; with an unlimited frame rate it takes the whole graphics card. | `port/game/common/frontend/interpolation.cpp` |
| `OPENRAC_FPS` | any (set) | Every 300 frames, logs the frames per second over that span. | `port/game/common/program/vsync.cpp` |
| `OPENRAC_HITCH` | any (set) | Logs each frame that took more than 1.25 times the frame time, with its duration in ms. | `port/game/common/program/vsync.cpp` |
| `OPENRAC_WATER_OFF` | `1` | Original Novalis water reference: disables enhanced water shading and simulation. Vulkan enhanced rendering otherwise loads a local `water.bin` bake beside the level manifest. | `port/enhanced/renderer/water.cpp` |
| `OPENRAC_WATER_VIEW` | `0-17` | Overrides live enhanced-water debug controls: 0 lit; 1-4 simulation; 5 direct; 6 reflections; 7 lighting; 8 mask; 9 captures; 10 GI fallback; 11 cached GI; 12 reference selection; 13 foam off; 14 foam mask; 15 reference foam; 16 shoreline mask; 17 reference shoreline. Unset keeps the live controls. | `port/enhanced/renderer/water_simulation.cpp` |
| `OPENRAC_WATCH` | `ADDRESS:COUNT[:i\|d\|l\|h],...` | Each frame, logs `COUNT` values (at most 32) from each hexadecimal game `ADDRESS`: floats by default, words with the third field `i`, words of an executable's global at the loaded level's copy of it with `d`, words of a level 0 global (`D_L00_`) at the loaded level's copy of it with `l` (`OPENRAC_LDATA`). `COUNT` is decimal. The third field `h` logs one 64-bit hash of `COUNT` words (any count; `100000:2031616:h` is all of RAM from 0x100000 up) in place of the values, to find where two runs' memory first differs. | `port/game/common/program/vsync.cpp` |
| `OPENRAC_MAP_WATCH` | `1` | rac2 NTSC v1.01: logs `[map watch]` lines when a level's map run list is built and the first frame after it stops adding up to 0x40000, with level, game mode and the changed bytes. The save packs that list, and a damaged one crashes it (T-41). It only reads. | `port/game/rac2/host/tools.c` |
| `OPENRAC_GUARD` | `FRAME:ADDRESS:BYTES[:SKIP]` | From window frame `FRAME` on, the first write (after `SKIP` of them) into `BYTES` bytes of game memory at `ADDRESS` ends the program with the host's stack, to find what corrupts them. `FRAME` and `SKIP` are decimal, `ADDRESS` and `BYTES` hexadecimal (default 4). | `port/game/common/program/vsync.cpp` |
| `OPENRAC_TRACE_INPUT` | any (set) | Logs a port's buttons and stick values, at most every 25 frames per port. | `port/game/common/frontend/input.cpp` |
| `OPENRAC_TRACE_CD` | any (set) | Prints each disc read (sector count, start sector, destination address) on stderr. | `port/game/common/lib/cdvd.c` |
| `OPENRAC_TRACE_MC` | any (set) | Prints each memory card command on stderr: its number, the file or folder (an open file for close, read and write), the mode, port or size, and the result. | `port/game/common/lib/mc.c` |
| `OPENRAC_TRACE_WAD` | any (set) | Prints each WAD decompression on stderr: its addresses, first four bytes and output size (rac1), or its addresses, compressed and output sizes (rac2, rac4). | `port/game/rac1/host/hand.c`, `port/game/common/lib/wad_routine.c` |
| `OPENRAC_TRACE_MISSING` | any (set) | On the first call to each function that has no C, also prints a host stack trace. Without it only the warning is logged. | `port/runtime/guest.cpp` |
| `OPENRAC_TRACE_RELOCATION` | any (set) | Reports level-code relocation: level addresses with no paired address nearby, searches of the executable's code in a level, and calls and hooks resolved inside level copies. | `port/runtime/guest.cpp` |
| `OPENRAC_TRACE_SIF` | any value but the empty string | Prints the first 32 SIF RPC binds and the first 32 SIF RPC calls on stderr, with their clients and servers. | `port/game/common/lib/kernel.c` |
| `OPENRAC_SOUND_LOG` | any (set) | Prints each command the game sends its sound driver, with its first four words and the reply, on stderr. | `port/game/rac1/host/hand.c` |
| `OPENRAC_HIT_LOG` | any (set) | Prints each hit sphere with a template, and the mobys it listed, on stderr. | `port/game/rac1/host/collision.c` |
| `OPENRAC_ITEMS_DEBUG` | `1` (not `0`) | Prints what the hero and each co-op figure hold, the pieces made, the classes decoded and the shots fired or kept from hitting, on stderr. | `port/game/rac1/host/figure_items.c`, `figure_shots.c` |
| `OPENRAC_ANIM_TRACE` | any (set) | Prints each co-op figure's animation as it is posed (its seq, blend target, key, next key, time and speed before and after, and what was done: run, blend, blending, snap) on stderr, one `ATRACE F` line each; the multiplayer mod prints the poses it sends, receives and shows beside them. | `port/game/rac1/host/play.c` |
| `OPENRAC_MOBY_EXTRA` | number | Going Commando: adds that many spare moby slots (at most 1,024) to every level loaded, as a mod's `moby_pool_raise` does; a mod's own request wins. | `port/game/rac2/host/moby_pool.c` |
| `OPENRAC_PICK_TRACE` | `1`, or `ITEM,...` | Going Commando: prints each target pick that `weapon_ignore_culling` widened and that took an enemy not drawn last frame (`[pick]` lines: the picking moby's class and weapon, the target, its distance, how many of its list were off screen), the Tesla Barrier's arcs to such enemies and the Tesla Claw's held targets kept off screen, on stderr. The items listed (`31,45`; any of 18, 24, 28, 31, 41, 43, 45) are widened as if a mod had asked, for runs without one. | `port/game/rac2/host/weapon_culling.c` |
| `OPENRAC_RAC2_DEATH_TRACE` | `1` | Going Commando: prints how Siberius's cart riders die, on stderr (`[death]` lines, `t=` the moby loop's tick). Each death SetDeathBits records of class 3369 (the riders), 3370 (the shooters) or 2722 (the riders' claws): its state, hidden bits (+0x34's 0x81), death path (the target record's +0x0E: 1 its owner's, 2 left to it), health, last weapon and the moby whose update recorded it (the Zodiac's gun, 3784, or none for a mod's). Each tick, for those classes: a slot first seen (state, hidden bits, death path, a rider's claws at pvars +0x330 and +0x334, ` copy` for an NG++ copy), its state into or out of 0, 10 and 11, hidden bits, death path and claws changing, its slot freed or given out to another class, and a claw whose rider is gone or is no rider (once). And the hero's sinking count (his record's +0x338, which counts up each frame he is below the sink height at +0x330: the ground probe's water or height-plane level, hero_l00_update_ground_contact): when it starts, every 15 ticks while it runs and when it stops, with his height, the sink height, the ground's material (+0x1490) and type (+0x149D), his state (+0x2294) and the moby the last collision line hit. | `port/game/rac2/host/death_trace.c` |
| `OPENRAC_PLAY_TRACE` | `WHAT,...` | Going Commando: runs the mods' play calls without a mod and prints what they see on stderr (`PTRACE` lines): each change of the phase, the level and the program loads, and the hero's pose every 120 frames. `figure` makes a co-op figure once the hero plays and poses it as the hero was 30 frames before, 2 units aside; `capture` takes the save 300 frames into play and checks it (and writes it to `OPENRAC_PLAY_TRACE_SAVE` when that names a file); `travel=N` leaves for level N 600 frames into play; `start=FILE` starts that save from the title, `start=N` a new game in level N. `copies` lists each placed enemy with what `moby_copy_check` says of it once a load, `copies=N` makes N copies of each one allowed; `copywatch` prints every 30 frames each copy near the hero and its original, and each death (`PTRACE copy death`, `orig death`); `mobys` prints every 30 frames the moby table's size, the pool's slots alive and free, the bolt pickups and the copies (`mobys,copies` also each copy's place, state and draw flags); `coins` lists the bolt pickups near the hero and `killnear=F` hits every enemy within 25 units from F frames in; `copykill=F` and `origkill=F` hit those copies (originals) hard every 30 frames for 600 frames from F frames into play, to see them die, drop their bolts once and go. | `port/game/rac2/host/play.c` |
| `OPENRAC_PLAY_TRACE` (rac3) | any, or `travel=N` | Up Your Arsenal: each change of the phase, the level and the program loads, and every 120 frames of play the hero's pose and the level's mobys (their count, the hero's slot, the first placed one, the bolts); `travel=N` leaves for level N 600 frames into play (once; `travel=N@F` after F frames). | `port/game/rac3-pal/host/play.c` |
| `OPENRAC_PLAY_TRACE_SAVE` | file path | The file `OPENRAC_PLAY_TRACE`'s `capture` writes the save it took to. | `port/game/rac2/host/play.c` |
| `OPENRAC_COLL_TRACE` | any (set) | Counts collision queries and hits by kind (line, sphere, capsule, sphere-mobys, hero-groups, boot line) and prints the totals on stderr every 2000 queries. | `port/game/rac1/host/collision.c` |
| `OPENRAC_COLL_CHECK` | `1`, or `N` | Runs every collision query twice: as `collision.c` computes it and as the retail kernel's own instructions do (hostgen asmc translates them from the disc into `asm_shadows.c`, never committed; floats through `ps2float.h`). Prints each query whose result, memory written, pose cache or hit registers (vf2.w, vf25..vf29) differ, and a tally every 5000 queries and at exit. `N` > 1 also compares all of RAM every Nth query. The game keeps `collision.c`'s result. Slow; for checking only. | `port/game/rac1/host/collision_check.c` |
| `OPENRAC_COLL_CHECK_PRINT` | number (400) | How many differing queries `OPENRAC_COLL_CHECK` prints per kind. | `port/game/rac1/host/collision_check.c` |
| `OPENRAC_UI_LOG` | any (set) | Logs the caller of each 2D quad routine call and each emitted quad. | `port/game/rac1/host/ui2d.c` |

### Renderer and timing switches

| Variable | Value | What it does | Read in |
| --- | --- | --- | --- |
| `OPENRAC_UNCAPPED` | any (set) | The frame loop does not wait for the next frame's time, so the game runs as fast as the machine allows; also forces one frame per tick (no interpolation) and no vertical sync. A measure, not a way to play. | `port/game/common/frontend.cpp`, `port/game/common/program/vsync.cpp` |
| `OPENRAC_NO_BLEND` | any (set) | Forces one frame per tick (no interpolation between ticks) and no vertical sync, whatever the frame rate setting. | `port/game/common/frontend.cpp` |
| `OPENRAC_FRAME_COST` | `N` (decimal) | Every `N` frames drawn (200 when `N` is 1 or less), logs what a frame cost on average and where: `scene`, `submit`, `gpu` (the switch calls glFinish after each frame, which lowers the frame rate a little) and `show`, with the last frame's draw calls and triangles. | `port/game/common/frontend/interpolation.cpp` |
| `OPENRAC_SLOW_FRAME` | `MS` | Every frame drawn takes that many milliseconds longer, as on a graphics card too slow for the settings, to check that the game's time does not slow with it. | `port/game/common/frontend/interpolation.cpp` |
| `OPENRAC_ANIM` | `0` | Draws every moby in its bind pose. Only the value `0` has an effect; unset or anything else animates. | `port/game/common/frontend/frame.cpp` |
| `OPENRAC_ENHANCED` | `1` | Enhanced rendering (probe GI, sun shadows, GTAO: `port/enhanced`), chosen at start for scripts and tests: `1` turns it on, any other value off. Unset or empty, it is on when `OPENRAC_PROBE_GI` is set to something other than `0`. The `enhanced_rendering` setting turns it on as well. | `port/renderer/gl/gl.cpp` |
| `OPENRAC_PROBE_GI` | path to a local `.orpg` bake (`0`: off; unset: the level's `sparse.orpg` in the `--probes` folder, when there is one) | Experimental terrain and moby fragment GI. Rejects a different region/level, changed scene or different bake settings; uncovered fragments retain original lighting. See [probe GI](../../port/enhanced/lighting/README.md). | `port/enhanced/viewer/probe_lighting.cpp`, `port/renderer/gl/gl.cpp` |
| `OPENRAC_PROBE_BRICKS` | path to a local `.orpb` bake (`0`: sparse fallback only; unset: discover the level's brick bake) | Selects the free-placement diffuse GI probe brick sidecar. | `port/enhanced/viewer/probe_lighting_load.cpp` |
| `OPENRAC_PROBE_BRICK_DEBUG` | `0` to `5` (default `0`) | Visualises free-probe brick candidate counts (`1`), contributors (`2`), support (`3`), overflow (`4`) or brick faces (`5`). | `port/enhanced/viewer/probe_lighting_atlas.cpp` |
| `OPENRAC_PROBE_DENSE` | path to a local `.orpg` bake (`0` or unset: none) | Registers one finer local region. Camera-distance and one-cell spatial fades; sparse fallback on invalid local samples. Bad assets leave the level grid active. | `port/enhanced/viewer/probe_lighting.cpp` |
| `OPENRAC_PROBE_REGIONS` | path to a local JSON manifest; `0` disables sidecar discovery | Registers finer regions via `{"regions":["relative.orpg",...]}`. When unset, discovers `<OPENRAC_PROBE_GI>.regions.json`. Compute builds complete 16Ã—16 tile masks; each fragment chooses up to two containing volumes. Supported resident sets upload once. See [region residency](../../port/enhanced/lighting/README.md#dense-regions). | `port/enhanced/viewer/probe_lighting.cpp` |
| `OPENRAC_PROBE_SKY` | `level` or `uniform` | The sky the probe bake must have been made with, in place of the bake profile's. Any other value leaves the GI off, with the reason in the log. | `port/enhanced/viewer/probe_lighting.cpp` |
| `OPENRAC_PROBE_SKY_INTENSITY` | a number, 0 or more | The sky intensity the probe bake must have been made with, in place of the bake profile's. A value that is not wholly a finite number of 0 or more leaves the GI off, with the reason in the log. | `port/enhanced/viewer/probe_lighting.cpp` |
| `OPENRAC_VK_UNIFORM_REUSE_OFF` | any (set; unset for the optimised path) | Vulkan profiling reference: redundant uniform writes dirty the default block; ordinary uniform descriptors include each upload offset. Default uses byte comparisons, dynamic uniform offsets and bounded per-frame descriptor reuse. Set before startup. | `port/renderer/vulkan/vkgl_internal.h` |
| `OPENRAC_EMBREE_MAX_ISA` | `sse2`, `sse4.2`, `avx`, `avx2`, `avx512` | The probe baker's Embree uses at most this instruction set. Embree otherwise picks the CPU's best, and its ray hits differ in the last bits from one set to another, so a bake differs a little between CPUs. The baker pin tests (`lighting_baker_pin`, `enhanced_baker_pin`) set `sse2`, which every x86-64 CPU has, so their hashes hold on any CPU. | `port/enhanced/lighting/embree_device.h` |
| `OPENRAC_GPU_BAKE` | any (set; unset for off) | The probe baker traces probe rays and probe placement rays on the GPU (Vulkan ray query) instead of Embree. Without a device that supports ray queries it logs why and uses Embree. | `port/enhanced/lighting/bake.cpp`, `port/enhanced/lighting/gpu_transport.cpp` |
| `OPENRAC_GPU_BAKE_CHECK` | any (set; unset for off) | With `OPENRAC_GPU_BAKE`, the baker also traces every 16th probe on the CPU and logs how far the GPU result differs. | `port/enhanced/lighting/bake.cpp` |
| `OPENRAC_GPU_BREADCRUMBS` | `0` disables | Record Vulkan render-graph progress on supported GPUs for device-loss reports. Default on. | `port/renderer/vulkan/diagnostics/gpu_breadcrumbs.cpp` |
| `OPENRAC_GPU_MARKERS` | any (set; unset for off) | Names timed GPU passes in AMD RGP and other Vulkan profilers. Requires configuring with `-DOPENRAC_GPU_MARKERS=ON` (default OFF) and active stats collection, such as `--debug-dump`. Label lookup and Vulkan label calls are compiled out otherwise. | `port/renderer/vulkan/commands/vkgl_commands.cpp`, `port/renderer/vulkan/context/vkgl_device.cpp` |
| `OPENRAC_GPU_PASS_TIMING` | any (set; unset for off) | Vulkan: every section timed on the GPU ends the render pass it falls in, at its start and its end, so that a tile-based GPU (Mali, Adreno, Apple) times it; otherwise its timestamps lie inside one pass and read about zero. Each split stores and loads the attachments again, so the frame is slower while it is on. Without it, a recording splits one frame in ten on a tile-based GPU by itself (stats::set_pass_sampling). | `port/renderer/vulkan/vkgl.cpp` |
| `OPENRAC_GPU_DRIVEN_OFF` | any (set) | Reference (Vulkan): instance visibility on the CPU and direct mesh draws, in place of the GPU-driven path. See [GPU rendering](RAC1_GPU_DRIVEN.md). | `port/renderer/vulkan/vkgl.cpp` |
| `OPENRAC_GPU_MATERIALS_OFF` | any (set) | Reference (Vulkan): each mesh's material uniforms and textures bound one by one; takes effect at the next shader reload. | `port/renderer/vulkan/draw/gpu_materials.inc` |
| `OPENRAC_VK_EFFECT_UPLOAD_REUSE_OFF` | any (set) | Reference (Vulkan): every effect texture upload is copied and hashed, and identical ones are not reused. | `port/renderer/effects/effects_draw.cpp` |
| `OPENRAC_SHADOW_SCISSOR_OFF` | any (set) | Reference: the hero shadow's stencil clear and composite cover the whole target, not only the area its volumes can reach. | `port/renderer/effects/shadows.cpp` |
| `OPENRAC_EFFECT_PAIRS_OFF` | any (set) | Reference: effect quads that take turns with two textures are drawn one texture a draw, not as one draw with both textures. | `port/renderer/effects/effects.cpp` |
| `OPENRAC_GAME_LIGHT_SHADERS_OFF` | any (set) | Reference: where only the game's own light is drawn (Classic), the full mesh shaders draw it, not their forms without the probe, reflection, fog and floating code. | `port/scene/level_renderer.cpp` |
| `OPENRAC_EFFECT_QUADS_OFF` | any (set) | The effect quads (glows, beams, particles) are not drawn. The display list does not hold them, so `regress.py oracle` leaves them out of the port's picture too. | `port/game/common/frontend/scene_effects.cpp` |
| `OPENRAC_HAZE_LOG` | any (set) | Logs, for the first 12 frames that draw frame-copy strips, every strip near them (TEX0, ALPHA, TEST, whether it samples the frame copy, its first vertex) and the heat haze patches `renderer::frame_copy_haze` makes of them, then whether the haze pass draws them. | `port/game/common/frontend/frame.cpp`, `scene_frame.cpp` |
| `OPENRAC_STRIP_FOG_OFF` | any (set) | Reference: draws the effect strips (the seas, Oltanis's ice) without their GS fog. | `port/game/common/frontend/frame.cpp` |
| `OPENRAC_STRIP_ONLY` | TBP,... | Only the effect strips whose texture starts at those GS blocks are drawn: one layer alone, to compare with `openrac-gsref --only "tex TBP/"`. | `port/renderer/effects/effects_draw.cpp` |
| `OPENRAC_STRIP_TRACE` | any (set) | Going Commando: every 500 effect strips the water and sea sheets draw (the draw callbacks before the mobys), a `[strips]` line on stderr with how many went to the window as native strip records and how many went the game's way, by the first thing missing (the list, the proven GS state, the fog line, the count, the material, the image, a refusal such as `OPENRAC_UI_REPLAY`). | `port/game/rac2/host/strips.c` |
| `OPENRAC_VK_PARTICLE_TEXTURE_REUSE_OFF` | any (set) | Reference (Vulkan): the texture of every visible particle is hashed, and none is reused. | `port/game/common/frontend/world.cpp` |
| `OPENRAC_VK_PALETTE_PARTIAL_OFF` | any (set) | Uploads the full Vulkan joint palette whenever any row changes. | `port/scene/level_instances.cpp` |
| `OPENRAC_VK_BULK_TEXTURE_UPLOAD_OFF` | any (set) | Stages baked lighting textures in the frame upload ring for comparison. | `port/renderer/vulkan/vkgl.cpp` |
| `OPENRAC_VK_RING_TRIM_OFF` | any (set) | Keeps Vulkan upload ring chunks until device shutdown for comparison. | `port/renderer/vulkan/commands/vkgl_commands.cpp` |
| `OPENRAC_VK_SURFACE_SCRATCH_OFF` | any (set) | Uses owned GTAO depth and water refraction targets for comparison. | `port/renderer/vulkan/graph/surface_copy.cpp` |
| `OPENRAC_VK_PIPELINE_STATS` | any (set) | Where the driver offers VK_KHR_pipeline_executable_properties: logs each new graphics pipeline's shader statistics (registers, instruction counts; names are the driver's) as `vulkan: pipeline stats program N modes [..] STAGE: name=value ...`, and each program's fragment size and `OPENRAC_*` defines at its link. Compute programs made from GL shaders log the same as `vulkan: pipeline stats compute program N ...`, named at their link by their first comment line. For profiling on a device (Adreno, Mali). | `port/renderer/vulkan/pipelines/vkgl_pipelines.cpp` |
| `OPENRAC_VK_SURFACE_SCRATCH_STATS` | any (set) | Adds scratch lease counts and device-local allocator bytes to frame statistics. | `port/renderer/vulkan/vkgl.cpp` |
| `OPENRAC_RENDER_OPT_OFF` | `NAME,...` or `all` | Switches the listed render optimisations of the registry off (`all`: every one), so their reference paths draw; an unknown name is warned of and ignored. Read once, at the first question the draw code asks. The names, what each lowers and how its frames are compared are in [RENDER_PERF.md](RENDER_PERF.md). | `port/renderer/settings/render_opt.cpp` |
| `OPENRAC_PVS_OFF` | any (set) | Profiling reference: no baked camera visibility (rooms the game hides then show); the F3 overlay has the switch too. See [Baked camera PVS](#baked-camera-pvs). | `port/scene/level_renderer.cpp` |
| `OPENRAC_PROFILE_MOBY_COLOUR` | any (set) | Adds CPU timings for moby material preparation, graph setup and draw recording to frame profiling. Subtract recording time from the combined graph and recording scope to measure graph overhead. The recording gauges split bindings from submission and show adjacent opaque indirect draws merged by Vulkan or separated by state changes. More than one state change can separate the same pair. | `port/scene/level_renderer.cpp` |
| `OPENRAC_RAC3_CHAINS` | N | Up Your Arsenal: the VIF codes of the first N display lists sent to VIF1, and the front end's state words, on stderr. | `port/game/rac3-pal/host/chain_census.c` |
| `OPENRAC_RAC3_NEXT` | `FRAME:LEVEL` | Up Your Arsenal, a development probe until its menus can be read: at the boot program's FRAME-th display list, writes what a menu's choice does (the front end's exit word and the level to go to), so the game loads that level's program itself, or frontbin for a LEVEL below zero. | `port/game/rac3-pal/host/program.c` |
| `OPENRAC_RAC3_HERO` | path | Up Your Arsenal: in a level, a line for each frame the hero's state words changed (and every 60th): level mode, state and its type, health, the combo's swing, the held item and gun with their ammunition, bolts, area, deaths, the last checkpoint, the level's progress flags, then the frames in the state, frames off the ground, position and the pad; `-` writes to stderr. The same file gets a `scene` line whenever the first flight's scene picker changes (`count`, `excl`, `playing`, the table and its used flags), outside levels too. | `port/game/rac3-pal/host/hero_log.c` |
| `OPENRAC_RAC3_FLIGHT_LOG` | any but empty or 0 | Up Your Arsenal: a line on stderr for each pass of the boot program's loading flight (`0x003BCE00`): the pass, whether the files count as read, the loader's state, the scene playing and its tick against its last, the approach flag, the tick stretch, the scene pack's parts (`0x001D8CD4`) and the flight's way (`0x001D8CE8` to `0x001D8CEC`). | `port/game/rac3-pal/host/loading.c` |
| `OPENRAC_RAC3_LOAD_SECONDS` | seconds, `0` for instant | Up Your Arsenal: how long the boot program's loading flight treats the files as still being read (default 10, about a retail disc load, and 8 for a flight from one planet to another), so the flight plays its laps and then the approach at normal speed. | `port/game/rac3-pal/host/loading.c` |
| `OPENRAC_RAC3_MAX_PLAYERS` | `2`-`16` | Lower the online room limit. The build defaults to eight. The server and disc can impose smaller limits. | `port/game/rac3-pal/host/mp_ui_server.c` |
| `OPENRAC_RAC3_MENU_LOG` | path | Up Your Arsenal: one line a frame of the front end's state words (mode, boot state, boot screen, the pad's held and pressed buttons) and every string the font printed, with its place; read by the scripted menu walk (`port/tools/game_checks/rac3/menus.py`). | `port/game/rac3-pal/host/menu_log.c` |
| `OPENRAC_RAC3_MOBYS` | `FRAME,...` | Up Your Arsenal, with `OPENRAC_RAC3_HERO`: at those frames, a line for each live moby within 500 units of the hero, in its log. | `port/game/rac3-pal/host/hero_log.c` |
| `OPENRAC_RAC3_BACKDROP` | `LEVEL:SECONDS` | Freeze the online menu's map and camera, including in CREATE GAME and staging. For example, `44:9.5` shows Metropolis 9.5 seconds into its flight. Levels 40 through 49, seconds 0 through 23. Wait for the read to finish. The graphics setting and memory limits still apply. | `port/game/rac3-pal/host/mp_backdrop_menu.c` |
| `OPENRAC_RAC3_FRONT_DEMO` | `online`, `servers`, `find`, `create`, `lobby`, `staging`, `loading`, `results`, `friends`, `clan`, `stats` or `settings` | Up Your Arsenal online play, test only: opens that screen of the online front end over the multiplayer menu with a made-up server behind it, so its look and its controls can be checked without one. | `port/game/rac3-pal/host/mp_front_demo.c` |
| `OPENRAC_RAC3_MP_FIXES_LOG` | any but empty or 0 | Up Your Arsenal multiplayer maps: each stock-bug fix (a gadget moby with no class, kill stealing, dead shooting, the flux light, the net clock's stalls...) the first times it acts, in the log. | `port/game/rac3-pal/host/mp_fixes.c` |
| `OPENRAC_RAC3_MP_HOST_TRUSTED` | any but empty or 0 | Up Your Arsenal online play, test only: the Multiplayer settings' **Host for trusted players only** switch starts on at each sign-in, so a scripted host creates a trusted-only room (CREATE2 flag TRUSTED). | `port/game/rac3-pal/host/mp_filters.c` |
| `OPENRAC_RAC3_MP_INVITATION` | path | Up Your Arsenal online play, test only, without the launcher's pipe (`OPENRAC_SIGNER` unset): the file's first line, `host:port [CODE]`, stands in for an invitation the player opened in the launcher. It is read at each ask (every few seconds while a game list is shown), so a script can write it once the room exists. | `port/game/rac3-pal/host/mp_filters.c` |
| `OPENRAC_RAC3_MP_PROBE` | `SECONDS` | Up Your Arsenal online, test only: every SECONDS of a match (and at events: a unit's or player's arrival and departure) one `probe` line per hero, networked unit, turret, node column and vehicle in the log, read from the game's own tables and never written; `harness/probe.py` lines the clients' lines up. | `port/game/rac3-pal/host/mp_probe.c` |
| `OPENRAC_RAC3_MP_PROBE_WARP` | `SLOT:X,Y,Z@SECONDS[+...]` | Up Your Arsenal online, test only (with `OPENRAC_RAC3_MP_PROBE` set; SLOT `*` is the first local hero): at SECONDS of the match the local hero of settings slot SLOT is put at X,Y,Z once, to stand a scripted player next to a turret or trooper. | `port/game/rac3-pal/host/mp_probe.c` |
| `OPENRAC_RAC3_MP_SCREENS` | any but empty or 0 | Up Your Arsenal multiplayer menus: logs each change of level 39's screen stack (the screen ids up to the top popup, the current screen and its focused widget) and each menu event the pad gives, to walk the lobby's menus. | `port/game/rac3-pal/host/mp_ui.c` |
| `OPENRAC_RAC3_MP_STOCK` | any but empty or 0 | Up Your Arsenal multiplayer maps: runs the game's own code with none of the port's stock-bug fixes, to compare. | `port/game/rac3-pal/host/mp_fixes.c` |
| `OPENRAC_RAC3_MP_UI` | path | Up Your Arsenal online play: a server description file ([MULTIPLAYER_LOBBY.md](MULTIPLAYER_LOBBY.md#4-what-a-server-describes)): its texts, its limit and its pages count until a server sends its own. For trying a description without a server. | `port/game/rac3-pal/host/mp_ui_server.c` |
| `OPENRAC_RAC3_NET_LOG` | any but empty or 0 | Up Your Arsenal online play: every Medius request and reply of the port's lobby and every game room packet, in the log. | `port/game/rac3-pal/host/mp_link.c` |
| `OPENRAC_RAC3_PROFILE` | `NAME[:PASSWORD]` | Up Your Arsenal online play, for scripted runs: a profile in the first slot when the card has none, and the PROFILES screen logs in with it once (the editor needs the on-screen keyboard). | `port/game/rac3-pal/host/mp_standins.c` |
| `OPENRAC_RAC3_STRIP_TRACE` | any (set) | Up Your Arsenal: every 256 hand-built strips the levels' strip routine is given, a `rac3 strips` line on stderr: how many went to the window as native strip records, how many the game's way for want of proven GS state, of an effect image, or because the window refused (`OPENRAC_UI_REPLAY`, no window). | `port/game/rac3-pal/host/render.c` |
| `OPENRAC_DEPTH_REUSE_OFF` | any (set) | Profiling reference: the GTAO prepass's depth is discarded before the world's colour pass instead of being reused. | `port/renderer/renderer.cpp` |
| `OPENRAC_RENDER_THREAD` | `0` disables | Vulkan worker for world recording, movie uploads, overlay draws and presentation, enabled by default with one world snapshot in flight. Mods that declare native Vulkan access or use legacy mod views force the game-thread path. Set to `0` to use the game thread for any Vulkan session. | `port/game/common/frontend/interpolation.cpp` |
| `OPENRAC_ADPF_OFF` | any (set) | Android: turns off the performance hint (ADPF) so a diagnostics recording can be compared with and without it. | `port/platform/performance_hint.cpp` |
| `OPENRAC_CAMERA` | `X,Y,Z,FX,FY,FZ`, or `cN@X,...;cN@X,...` | Forces the camera's eye and forward (as the debug drawer shows them) before every view build. No roll. The list form holds each view from N window frames after control. Debugging only: the game's logic reads the camera too. Routes: a step's `camera`. | `port/game/rac1/host/camera_override.c` |
| `OPENRAC_CAMERA_INSTANCE_CULL_OFF` | any (set) | Profiling reference: camera culling of aggregate groups only, with no per-instance frustum planes. | `port/scene/level_renderer.cpp` |
| `OPENRAC_CAMERA_LATCH_LOG` | any (set) | Logs each tick's camera turn and the camera latch's guess for it ([SETTINGS.md](SETTINGS.md#the-camera-between-ticks)). | `port/game/common/frontend/camera_latch.cpp` |
| `OPENRAC_HERO_SHADOW` | any (set) | Enables the separate Ratchet map independently; also enabled automatically with sun cascades. Main light grounded, downward cue airborne. See [hero shadow](../../port/enhanced/docs/RAC1_HERO_SHADOW.md). | `port/game/common/frontend/world.cpp` |
| `OPENRAC_SHADOW_FILTER_REFERENCE` | any (set; unset for default) | Compiles the original 36-read sun/hero PCF filter instead of the normal 16-texel kernel. Set before startup; the default path has no depth-tie fallback. See [filtering](../../port/enhanced/docs/RAC1_SUN_SHADOW.md#unique-texel-pcf-filtering). | `port/enhanced/viewer/probe_lighting.cpp` |
| `OPENRAC_MOBY_SPHERE_CULL_OFF` | any (set; unset for default) | Leaves animated instances unbounded for native camera/cascade culling. Re-evaluated on the next instance upload; rigid meshes keep their native boxes. | `port/scene/level_instances.cpp` |
| `OPENRAC_SHADOW_SOLID_OFF` | any (set; unset for default) | Uses the original alpha-capable shader for opaque static sun casters. Profiling counters `sun solid draws` / `sun alpha draws` show cascade shader use. See [sun shadows](../../port/enhanced/docs/RAC1_SUN_SHADOW.md#opaque-static-caster-shader). | `port/scene/shadow_casters.cpp` |
| `OPENRAC_SHADOW_BATCH_OFF` | any (set; unset for default) | Submits shadow casters in model order instead of grouping GPU commands by shader and skinning mode. Use to compare indirect-call counts and shadow output. | `port/scene/shadow_casters.cpp` |
| `OPENRAC_SHADOW_ATLAS_OFF` | any (set; unset for default) | Uses separate shadow targets instead of the indexed-viewport atlas; retains batching across layers. | `port/scene/level_shadows.cpp` |
| `OPENRAC_OPAQUE_COLOUR_BATCH_OFF` | any (set; unset for default) | Restores opaque colour in per-layer order. The default Vulkan material path groups solid and alpha-capable opaque colour across enabled layers when reusing the world depth prepass. | `port/scene/level_renderer.cpp` |
| `OPENRAC_OPAQUE_EFFECTS_OFF` | any (set; unset for default) | Draws opaque effects in their original passes. | `port/game/common/frontend/scene_frame.cpp` |
| `OPENRAC_SKY_SPRITE_ORDER_OFF` | any (set; unset for default) | Draws the sky's sprites (stars) with the world's effects, over every sky shell, as before. By default they go between the shells in the game's order, so the planets drawn after them cover them. | `port/game/common/frontend/world.cpp` |
| `OPENRAC_OPAQUE_SPECIALISE_OFF` | any (set; unset for default) | Restores the combined opaque and general static translucent shaders. The specialised Vulkan material path separates static solid, static cutout, opaque moby and static translucent programs, retaining layer-uniform skinning and probe controls. | `port/scene/level_renderer.cpp` |
| `OPENRAC_PROBE_FAST_OFF` | any (set; unset for default) | Enhanced: the blended static passes (glass, water, foliage) read full probe light again. By default they read one probe volume without the depth test of each probe and filter shadows with four taps, which is much cheaper where they cover the screen several times. Same as `OPENRAC_RENDER_OPT_OFF=probe-fast-blended`. | `port/scene/level_renderer.cpp` |
| `OPENRAC_SHADOW_LAYER_REFERENCE` | any (set; unset for default) | Uses per-layer shadow buckets and separate targets. Detailed sun timing also uses separate targets. | `port/scene/level_shadows.cpp`, `port/scene/shadow_casters.cpp` |
| `OPENRAC_SHADOW_GATHER_OFF` | any (set) | Reference: 16 individual shadow texel fetches in place of gathers; takes effect when the level is loaded again. | `port/enhanced/viewer/probe_lighting.cpp` |
| `OPENRAC_SUN_RECEIVER_CULL_OFF` | any (set) | Reference: square shadow-map caster bounds for the sun's cascades. | `port/scene/shadow_casters.cpp` |
| `OPENRAC_SUN_DEPTH_CLAMP` | `1` | Tests hardware depth clamp on Vulkan directional shadow maps where supported. | `port/scene/shadow_casters.cpp` |
| `OPENRAC_SUN_INSTANCE_CULL_OFF` | any (set) | Profiling reference: every instance of a cascade group that survives culling is kept. | `port/scene/shadow_casters.cpp` |
| `OPENRAC_SUN_TIMING_DETAIL` | any (set) | GPU timers per cascade and per layer for the sun's shadows, at a higher profiling cost; otherwise the four whole-map timers, which include the clears. | `port/scene/level_shadows.cpp`, `port/scene/shadow_casters.cpp` |
| `OPENRAC_TEMPORAL_UPSCALER` | `asr` or `fsr3` | The temporal upscaler behind Enhanced temporal reconstruction: Arm Accuracy Super Resolution (fragment passes, made for phone GPUs; needs 16-bit shader arithmetic) or AMD FSR 3.1. Unset, ASR on a Qualcomm (Snapdragon) GPU and FSR 3.1 elsewhere; ASR falls back to FSR 3.1 when it cannot start. | `port/enhanced/asr/asr_context.cpp` |
| `OPENRAC_PASS_TAPE` | `1` or `0` | Vulkan: whether a pass's commands are kept on the CPU and recorded into the frame's buffer at its end, not into a secondary buffer (`vk-pass-tape`); unset, only on Adreno before 650, which turns its low-resolution Z off for secondary buffers. | `port/renderer/vulkan/vkgl.cpp` |
| `OPENRAC_TILE_BASED` | `1` or `0` | Vulkan: whether the device is treated as tile-based, where the optimisations that save attachment traffic and vertex binning default on; unset, Arm, Qualcomm, Apple and Imagination GPUs are. | `port/renderer/vulkan/vkgl.cpp` |
| `OPENRAC_EARLY_LIGHTING_OFF` | any (set) | Reference: full-resolution GI and cascades; takes effect when the level is loaded again. | `port/enhanced/viewer/early_lighting.cpp` |
| `OPENRAC_EARLY_UPSCALE` | `0` or `1` | Desktop Vulkan regression testing for the Android full-resolution early GI and cascade compute resolve. Android selects it on supported devices. | `port/enhanced/viewer/early_lighting.cpp` |
| `OPENRAC_CLOUD_SHADOWS_OFF` | any (set) | Reference run with cloud shadows disabled. | `port/game/common/frontend/scene_frame.cpp` |
| `OPENRAC_SUN_SHADOWS` | `0`: off; otherwise on in gameplay | Four sun cascades (nearest 2048, others 1024), 256-unit range, filtered comparisons. Full occlusion blocks the directional light. GI is evaluated separately. Suppresses stencil shadows. See [sun shadows](../../port/enhanced/docs/RAC1_SUN_SHADOW.md). | `port/game/common/frontend/world.cpp` |
| `OPENRAC_PROBE_RAYS` | integer, default `1024` | Expected bake ray budget for activation. Must match the ray budget used by the bake. | `port/enhanced/viewer/probe_lighting.cpp` |
| `OPENRAC_PROBE_VIEW` | `original`, `combined`, `indirect`, `direct`, `coverage` | Comparison view (default combined). Coverage uses green for dense probes, blue for coarse probes, and magenta where neither can be sampled. Mixed coverage blends green and blue. Requires a valid bake. | `port/enhanced/viewer/probe_lighting.cpp` |
| `OPENRAC_PROBE_BACKLIGHT` | `1` | Adds original artistic back-light factors to experimental direct lighting. Default off to match the Lambertian bake. | `port/enhanced/viewer/probe_lighting.cpp` |
| `OPENRAC_PROBE_SPHERES` | `1`, `xray`, or `all` | Usable probes are cyan (sparse), green (dense), or gold (relocated). `1` is depth-tested within five grid spacings. `xray` shows hidden portions within ten spacings. `all` shows every resident region's bounds and includes magenta invalid slots in range. | `port/enhanced/viewer/probe_lighting.cpp` |
| `OPENRAC_UI_REPLAY` | any (set) | Replays the game's own GS packets for the 2D layer instead of drawing its quads natively, for comparing. | `port/game/common/frontend/world.cpp` |
| `OPENRAC_UI_SKIP` | `NAME,...` | The listed 2D routines (matched by substring against the list, for example `func_001F5800`; `func_001F5148` for the letterbox bars) send the game's own packets instead of native quads, for bisecting. `rac3_effect_masks`: Up Your Arsenal's alpha-fail mask quads (the refraction masks, TEXTURES.md section 4) keep their older draw, `openrac_game_effect_quad` and its marker, instead of a native material; the draw state capture runs on, so one program compares the two (PAL and NTSC-U alike). | `port/game/rac1/host/ui2d.c`, `port/game/rac3-pal/host/render.c` |
| `OPENRAC_UI_RESIDUAL` | any (set) | Logs, once each, the kinds of 2D primitive still drawn from the game's GS packets rather than as native quads (`ui residual:`), where each lands (`ui residual at:` the draw's number, primitive, texture block, corner in the game's 2D pixels, colour, texture size and blend words), and each fixed packet the display list refers to (`ui residual ref:` the tag's address and the packet's address and size, which names the game's routine that sent it). | `port/renderer/direct/direct.cpp`, `port/game/common/frontend/frame.cpp` |
| `OPENRAC_SHOW_MISSING` | any (set) | Draws textured primitives whose texture has not been uploaded with the magenta placeholder; by default such draws write nothing. | `port/renderer/direct/direct.cpp` |
| `OPENRAC_NO_PUMP_FIBER` | any (set) | Windows only: runs the game and the window pump in one loop instead of in separate fibers, for comparing. | `port/platform/pump.cpp` |

### Other

| Variable | Value | What it does | Read in |
| --- | --- | --- | --- |
| `OPENRAC_STRICT` | `1` | Stops with a fatal error on a call to a code address that no function of the port has, instead of going to the unknown-function handler. Only a value starting with `1` counts. | `port/runtime/guest.cpp` |
| `OPENRAC_ROUND_NEAREST` | any | The game's thread keeps the host's rounding to nearest instead of the EE's toward zero, to compare ([HARDWARE_SEMANTICS.md](HARDWARE_SEMANTICS.md), item 1). | `port/game/common/main.cpp` |
| `OPENRAC_DENORMALS` | any | The game's thread keeps the host's denormal floats instead of reading and making them as zero, as the EE does, to compare (item 1). | `port/game/common/main.cpp` |
| `OPENRAC_GPU` | `integrated` | Linux: leaves the choice of graphics card to the system. Otherwise the port asks for the discrete card (NVIDIA's PRIME offload when its driver is loaded, else Mesa's `DRI_PRIME` for the card with the most memory) unless `DRI_PRIME` is already set. | `port/platform/window.cpp` |
| `OPENRAC_GPU_DRIVER_DIR` | folder | Android: the folder of the GPU driver package chosen in the launcher ([ANDROID.md](ANDROID.md)); set by the launcher. | `port/android/gpu_driver.cpp` |
| `OPENRAC_GPU_DRIVER_LIBRARY` | file name | Android: the package's Vulkan library, in `OPENRAC_GPU_DRIVER_DIR`. Without both, the game uses the system's driver. | `port/android/gpu_driver.cpp` |
| `OPENRAC_UI_COLORS` | `NAME=#RRGGBB[AA],...` | The launcher's theme for the options drawer, in app.css's names without their dashes (`panel=#1d1d28,amber=#ffb443,...`); set by the launcher from Settings, Theme, and on Android the game's accent (`launcher/core/src/theme.rs`). Unknown names and malformed values keep the launcher's own colours. | `port/game/common/ui_colors.cpp` |
| `OPENRAC_NATIVE_LIBRARY_DIR` | folder | Android: the app's native library folder, where libadrenotools finds its hook libraries; set by the launcher. | `port/android/gpu_driver.cpp` |

### Build-time

| Variable | Value | What it does | Read in |
| --- | --- | --- | --- |
| `OPENRAC_CLANG` | path to a `clang` binary | The Clang that hostgen uses to read the decompilation's C. Without it, hostgen takes the first of `clang`, `clang-18`, `clang-17`, `clang-19`, `clang-20` on `PATH`. | `port/tools/hostgen/clangast.py` |
| `OPENRAC_PRIORITY` | `normal` | The build (`tools/build_port.py`), the level export (`extractor/extract.py port`, the launcher's Get the levels ready) and the lighting bake keep the priority they were started with, instead of going below normal with every program they start. Below normal leaves the desktop usable, but on a CPU with performance and efficiency cores Windows can keep such work on the efficiency cores even with nothing else running. Any other value, or none, lowers it. With `OPENRAC_BUILD_JOBS=all` or `OPENRAC_EXTRACT_JOBS=all` no thread is kept back either. | `tools/openrac_common/background.py` |

### Vulkan uniform and descriptor submission

Default uniforms are compared byte for byte before becoming dirty. Changed
constants receive immutable frame-ring uploads; a dynamic uniform-buffer offset
selects each draw's snapshot without changing resource descriptors. Named
uniform/storage blocks keep their binding semantics. Descriptor keys include
buffers, block offsets/ranges, sampler views and sampler state. Each program
keeps up to 256 combinations per frame plus its latest set. Frame changes retire
keys; relinking clears the cache. Frame-slot fences control pool and ring reuse.
Genuine constant changes upload the whole default block.

`--debug-dump` includes `vk_uniform_uploads`, `vk_uniform_upload_kb`,
`vk_uniform_writes_skipped`, `vk_descriptor_sets` and `vk_descriptor_reuses`.
`vkgl::submission_counters()` exposes cumulative counters to native fixtures.

```sh
ctest --test-dir port/build/release -R '^vulkan_uniform(_reference)?$'
```

The synthetic checks cover snapshots, texture switches, arrays/transposes,
ignored locations, frame slots, readback flushes and upload-ring rollover.

### Vulkan GPU timings

Vulkan scope boundaries both use pipeline BOTTOM timestamps. They measure
completion intervals and can include dependency waits; they do not isolate
active shader execution. Adjacent work can overlap inside the GPU pipeline.
CPU and GPU times also overlap and should not be added. See
[Vulkan timestamp semantics](https://docs.vulkan.org/refpages/latest/refpages/source/vkCmdWriteTimestamp.html).

Moby/tie GPU subpasses have separate timers; their parent rows report CPU time
to avoid double-counting. Optional GPU labels require an
`OPENRAC_GPU_MARKERS=ON` build, the runtime switch and active stats collection.

### Probe sampling

The sampler skips zero trilinear weights before metadata reads, atlas reads
after a zero behind-surface guard, and irradiance reads when distance visibility
reduces weight to zero. Valid/facing support is accumulated before visibility
rejection: blocked dense samples must stay dark instead of restoring sparse GI.

Use original, indirect and coverage views to distinguish compatibility, placement
and visibility problems. Green coverage is not proof of correct illumination.
See the [GI guide](../../port/enhanced/docs/RAC1_PROBE_GI.md#limits-and-troubleshooting).

### Game moby bounds in native culling

The frontend converts the game's animation-maintained sphere at moby +0x00 from
packed to world units, including radius. Skinned instances use its padded box
for camera/cascade tests; rigid meshes keep tighter transformed boxes. Sphere
metadata stays on the CPU. Camera compaction preserves opaque, glow, translucent
and additive order. Metal keeps the full list because its shader shifts depth.
Cascade culling uses its own light frustum, not camera survivors.

Missing, nonpositive or nonfinite bounds stay visible. Replacement meshes,
debug stand-ins and objects with their own cameras do not receive authored
bounds. Interpolation encloses both endpoint poses and the displayed transform's
stretch, including nonuniform scale/shear. Missing endpoints or singular
transforms retain the instance. `OPENRAC_MOBY_SPHERE_CULL_OFF` selects unbounded
animated instances for comparison.

### Baked camera PVS

`OPENRAC_PVS_OFF=1` disables baked camera occlusion; F3 also exposes the switch.
Vulkan and OpenGL/ES both use it: it is part of the picture, not only a speed-up
(Pokitaru's rooms under the sea floor show from the water without it). RAC1 exports contain optional `pvs.json` / `pvs.bin`;
add them to an existing export with:

```sh
python extractor/occlusion.py <owned-disc.iso> <port-levels-directory>
```

Terrain mappings check counts/triangle keys for staleness. Ties use placement
keys; live mobys use +0x36, with invalid keys/spawned objects visible. Shrubs have
no mapping. Geometry overrides and edited tie/moby placements disable baked PVS.

Each camera selects a 128-byte mask for its 4-unit cell, conservatively unioning
adjacent cells when the exact cell is absent. With no cell or neighbour (deep under
water, out of bounds) the last mask found stays, as in retail; before any, everything
shows. Missing/invalid data keeps objects
visible; no mask carries across levels. UI/render-to-texture mobys use their own
camera. PVS does not affect gameplay, animation or shadow-caster submission.

Camera passes use separate compact buffers, including transparent/metal passes.
Terrain indices are cached by mask, preserving opaque material runs and blended
order; shadow maps keep the original indices. PVS data is excluded from GI
fingerprints, so adding it does not require rebaking lighting.

Frame dumps expose `pvs enabled`, `pvs <layer> instances culled` and
`pvs <layer> primitive passes culled`. The last counts primitive/pass pairs,
not unique fragments. Counts precede frustum rejection and may overlap it.

### Repeatable rendering comparisons

Keep scene, camera, inventory, resolution, settings and probe inputs matched.
Wait for loading, automatic movement and pipeline creation to settle. Exclude
capture/readback frames from timing, and compare both run orders. Report geometry,
CPU submission and per-pass GPU time alongside frame intervals.

`port/tools/perf/orxon_start.py` automates a neutral-stick RAC1 NTSC Orxon ship-exit
scene, grants the required inventory and checks stable hero/camera state:

```sh
python port/tools/perf/orxon_start.py --exe <game.exe> --data <game-data> --levels <port-levels> --probes <orxon.orpg> --out <new-results-directory>
```

Set `--sky-intensity` to match the supplied bake. The tool checks bake activation,
PVS, depth reuse and timing availability. Use the same warmup/sample window for
both paths and keep generated output untracked. For backend switches, counters
and resource lifetime, see [GPU rendering](RAC1_GPU_DRIVEN.md).

## Freecam

The free camera is photo mode's (Game tab, [PHOTO_MODE.md](PHOTO_MODE.md)). For a live view set
Scene > Time to **Live**. In developer mode, L3+R3 starts it, and the Camera tab has **Culling**.

**Culling** shows what the game's camera (or a shadow cascade) would draw while you fly aside.
**Main camera** draws its frustum in yellow. Red, green, blue and purple are the shadow maps,
nearest to farthest, when enhanced shadows are on. Cascade views skip the camera's PVS. Hidden
edges are faint and do not write depth.

While the free camera or its glide back is drawn, culling follows the drawn camera and the
level's baked visibility (PVS) is skipped. The glide swings round Ratchet and keeps out of the
level's walls (`collision.glb`). The free camera shows only what the game submitted: it cannot
revive mobys or effects the game culled.

While it is on, the F3 **Game** section shows the drawn camera. **Copy freecam JSON** copies its
position and forward vector for a review task's `camera` field.

## Meat Proxy Review

Enable `OPENRAC_DEVELOPER=1` and open **Developer > Meat Proxy Review**.
Use `OPENRAC_OVERLAY=meat-proxy-review` to open the window on startup. Set
`OPENRAC_MEAT_PROXY_REVIEW` to choose a queue file. The default is
`meat-proxy-review.json` in the system temp folder. Use a unique, stable ID for each task. Camera position is
world XYZ, and forward is a nonzero XYZ direction with Z up. The optional `game`
field limits the queue to the named game build.

```json
{
  "game": "rac1-ntsc",
  "tasks": [
    {
      "id": "kerwan-roboshack",
      "title": "Al's RoboShack",
      "description": "Compare the interior lighting with classic mode.",
      "level": 3,
      "camera": {"position": [263.98, 97.26, 56.5], "forward": [0, 0.994, -0.108]}
    }
  ],
  "reviews": {}
}
```

**Open view** uses the current level if it is already playable, or travels to the
requested level and skips the ship flight and landing. A task with a `camera`
opens in freecam. Omit `camera` to use the native gameplay camera and controls.
An optional `hero_anchor` gives the hero's world XYZ position when the stop opens.
Use it for a verified playable location or a gameplay trigger.
For streamed levels, `scene_chunk` can name the chunk to load before teleporting
(currently supported in Going Commando NTSC-U v1.01). Use chunk 0 to return to the main area.
Set `pause_after_open` to true to hold gameplay once the view has been captured, for example in a boss arena.
**Next view** and **Previous view** move through the task order and open that
stop. A top-level `"open_first": true` opens the first stop once the game is
playable after the window first loads the queue. **Return to gameplay** releases
freecam so you can walk or play from the hero's current position.
**Save current camera** replaces the selected task's position and facing with
the rendered camera in that task's level, including freecam when it is active.
**Yay**, **Nay**, and **Save feedback** write the selected task's feedback and
verdict under its ID in `reviews` in the same JSON file. Use **Reload JSON** after
editing the task list externally. **Delete task** removes the selected task and
its saved feedback after confirmation. Run a test session without a memory card if you
want to keep review travel separate from normal play.
