# The PC settings

What the port adds to a game's own options for a PC's display: the settings,
their keys in the settings file, how the window paces its frames against the
game's tick, what was found about the PAL game's 50/60 Hz option, the graphics
card checks, and where a frame's time goes. Section 6 compares the
settings with what OpenGOAL and ReRAC give their players; section 8 the game
fixes, which switch the port's changes back to the console's behaviour.

Code: [settings.h](../../port/game/common/settings.h) (the settings and the
file), [options_menu.cpp](../../port/game/common/options_menu.cpp) (the rows
on the game's Video options page),
[frontend.cpp](../../port/game/common/frontend.cpp) (the window, pacing,
`apply_settings`), [window.h](../../port/platform/window.h) (SDL: display
modes, the context, the graphics card).

## 1. The settings

The file is `<data home>/openrac/settings/<id>.ini` (`--settings FILE` names
another), `key = value` a line, `#` for a comment. It is read at start and
written whenever a setting changes. An unknown value is reported in the log
and the default used; an unknown key is ignored. `<data home>/openrac`, where
the memory cards are too, is `%LOCALAPPDATA%\openrac` on Windows,
`~/Library/Application Support/OpenRAC` on macOS and `$XDG_DATA_HOME/openrac`
(or `~/.local/share/openrac`) elsewhere. On Windows, older builds kept it in
`.local/share/openrac` under `HOME` or the folder the game started in; the
game copies that folder's cards and settings over once and renames it
`openrac.moved`. Some development builds of the launcher kept them in its
install folder; the launcher moves those to `<data home>/openrac/migrated/`,
beside the ones in use.

Every setting but the game fixes is in the in-game menu (the desktop's menu window, the drawer on
a touch screen). The game's own **Options, Video** page (Ratchet & Clank and
Going Commando, title and pause menu) shows a short list of the same entries,
like a console's: Display mode (desktop only), Picture, Field of View, HUD
(with a picture wider than 4:3), Render scale, Anti-aliasing, Anisotropic
filtering, Draw distance, Frame rate, VSync, Frame counter, HDR and Enhanced
graphics (when it can be used). The game fixes are not in the game's menus:
they are switched in the launcher (section 8).
Both read one list ([menu_catalog.cpp](../../port/game/common/menu_catalog.cpp),
the entries marked `kGamePage`), so a row shows the same value and steps the
same way in both. The page scrolls with the cursor. **Cross** or **Right**
moves a row to its next value, **Left** to the one before. A change is applied
and saved at once: no setting needs the game started again. Enhanced Graphics
uses one sample per pixel. The Anti-aliasing row keeps the saved MSAA choice
for standard graphics.

Probe lighting is required by enhanced graphics and follows its master switch.
The legacy `probe_lighting` key is accepted but ignored and is omitted when saving.

| Row | Key | Values (default first) | What it does |
|---|---|---|---|
| Display mode | `display_mode` | `windowed`, `borderless` | A window, or a window covering the desktop at the desktop's own mode (borderless full screen, as DX12 games do: the display never changes mode, Alt+Tab is instant; on Windows a Vulkan swapchain tells the driver not to take exclusive full screen either). There is no exclusive full screen: an older file's `fullscreen` is read as `borderless`. F11 and Alt+Return go between the window and borderless. A first start (a file with no `display_mode`, nor the older `fullscreen`) is `borderless`; a file that has either keeps what it says, and a hidden window or an offscreen video driver (checks, tools) keeps the window |
| Monitor | `monitor` | `0`, `1`, `2`, ... | The display borderless covers, and the one the window opens on: `0` is wherever the window is, `1` the first display SDL lists (the primary one) |
| (the window) | `window_size` | `WIDTHxHEIGHT` | The window's size when last sized, kept for the next start. Absent: 1280 x 960, or as wide as `aspect` makes it |
| Picture | `aspect` | `4:3`, `16:10`, `16:9`, `21:9`, `32:9`, `window`, `custom` | The picture's shape. A wider one keeps the game's vertical field of view and shows more of the world to the sides; the seas, lava and sand the game's draw callbacks send are culled against the wider view too ([rac1/host/wide_view.c](../../port/game/rac1/host/wide_view.c)). `window`: whatever the window's shape is (never narrower than 4:3). `custom`: `aspect_custom` |
| | `aspect_custom` | `16:9`, any `X:Y` | The shape `aspect = custom` uses, `64:27` for one; a shape narrower than 4:3 is held to 4:3 |
| Field of View | `gameplay_fov` | `100` (default), `80` to `120` in steps of 5 | Under **Graphics > Picture**, adjusts the gameplay camera relative to its original field of view. Drag the slider, tap its arrows or use D-pad left and right. The world under the pause menu keeps it; cutscenes keep their original framing. The game's view tests (moby effects, liquids, fires, air traffic) open with it, sideways and up and down, as they do sideways for a wider picture. |
| HUD | `hud` | `centre`, `edges` | In a picture wider than 4:3: the HUD where the game put it, in the 4:3 middle, or the elements the game anchors to the left or right of the screen (the weapon, the bolts, the side meters) out at the picture's sides. Menus and text stay in the middle either way |
| Render scale | `render_scale` | `100`, `50`, `75`, `125`, `150`, `200` (a file may hold 25 to 400) | The frame's resolution as a percentage of the picture's pixels in the window. Over 100 is supersampling; enhanced rendering caps the effective scale at 100 without changing the saved value. Under 100 is for a slow graphics card. The frame is never larger than 8192 pixels a side |
| Anti-aliasing | `msaa` | `1` (`off`), `2`, `4`, `8`, `16` | Samples per pixel in standard graphics, up to the device limit (`GL_MAX_SAMPLES`). Enhanced Graphics always uses one sample. Default `4`; `1` on a weak GPU (below) |
| Enhanced rendering (experimental) | `enhanced_rendering` | `0` (default), `1` | Whether the game makes the enhanced renderer at all (probe lighting, modern sun/Ratchet shadows, GTAO; [port/enhanced](../../port/enhanced/README.md)). Read at start; Vulkan only. Ratchet & Clank (PAL, NTSC-U) and Going Commando (its three discs). Off, none of it is made and the game draws exactly as a build without it. The launcher's Mods tab writes it (**Enhanced graphics**, a built-in entry with the keys below on its page) and then plays with Vulkan (`OPENRAC_GL_API=vulkan`) and the player's probe bakes (`--probes <data>/probes/<version>`), which it makes from their own extracted levels. From a shell, `OPENRAC_ENHANCED=1` does the same as the key; `OPENRAC_ENHANCED=0` keeps it off |
| Enhanced graphics (F4) | `enhanced_graphics` | `1` (default), `0` | With enhanced rendering on: the in-game master switch for probe lighting, modern sun/Ratchet shadows, GTAO and FSR. Turning it off restores original lighting/stencil shadows and native rendering without changing individual preferences |
| Preset | (no key) | `Classic`, `Balanced`, `Cinematic`, `Custom` | Enhanced menu only. Sets the costly options together and saves each under its own key. Classic keeps the game's own light with modern shadows and needs no lighting bake: bounced light off, colour correction off, 100% render scale, no upscaling, Medium shadow quality, Soft shadow filtering, Low ambient occlusion (drawn over the world), modern water off, motion blur off and Normal texture upscaling. Balanced, Cinematic and bounced light need the level's lighting prepared in the launcher; without it they are greyed out. Balanced uses bounced light, 100% render scale, Balanced upscaling and Medium shadow quality, with the other options as Cinematic. Cinematic uses bounced light, ambient occlusion, modern water, 100% render scale, Quality upscaling, High shadow quality, Soft shadow filtering, Performance occlusion, motion blur on, colour correction on and Edge-aware texture upscaling. A manual change to one of these options can make the preset Custom. A new settings file starts at Balanced on Android and Apple Silicon, at Cinematic elsewhere |
| Bounced light | `bounced_light` | `1` (default), `0` | Enhanced menu, Advanced. Light from the baked probes that bounces off walls and floors. Off keeps the game's own light; a sun shadow then takes only the sun's part of it. Needs the level's lighting prepared in the launcher |
| Reflections | `reflection_probes` | `1` (default; `0` on Android and Apple Silicon), `0` | Enhanced menu, Advanced. Chrome and glass mirror the level from the baked captures. Off keeps the game's own chrome. Needs bounced light. On in the Cinematic preset |
| Modern water | `modern_water` | `1` (default), `0` | Enhanced menu, Advanced. Water with waves and ripples where a level has it. Off keeps the game's own water |
| Temporal upscaling | `temporal_quality` | `off`, `native-aa`, `quality` (default; `balanced` on Android and Apple Silicon), `balanced`, `performance` | Enhanced Vulkan only, with compatible probe data. Reconstructs the world before the full-resolution HUD, with Arm ASR on a Snapdragon (Qualcomm) GPU and AMD FSR 3.1 elsewhere (`OPENRAC_TEMPORAL_UPSCALER`); no frame generation. Quality uses a 1.5x display-to-render ratio, Balanced 1.7x and Performance 2x. Native AA uses the existing render resolution. Requires a build with `OPENRAC_FSR3`; unsupported backends keep native rendering |
| Upscaling sharpening | `temporal_sharpness` | `0.0` to `1.0` (default `0.2`) | RCAS sharpening after temporal reconstruction; zero disables sharpening |
| Probe spheres | `probe_spheres` | `0` (default), `1` | Enhanced Settings placement overlay: cyan sparse, green dense, gold relocated. The session-only **Show invalid probe slots** option adds magenta markers. Spheres follow camera and region selection |
| Medial axis | `medial_axis_debug` | `0` (default), `1` | Enhanced > Diagnostics: green centre paths, pink junctions and white component centres from the bake |
| Environment probes | `environment_probe_debug` | `0` (default), `1` | Enhanced > Diagnostics: mirror spheres show each capture; cyan reflection bounds and faint hidden wire markers show coverage |
| Modern shadows | `enhanced_shadows` | `1` (default), `0` | Independently toggles sun cascades and Ratchet's shadow map in the Enhanced Settings window. Off restores original stencil shadows while keeping GI and GTAO preferences |
| Volumetrics | `volumetric_quality` | `off` (default), `medium`, `high` | Experimental, available in the in-game enhanced developer panel only. Medium uses 16-pixel columns and 96 depth slices. High uses 12-pixel columns and 120 slices. Saved `low` settings load as Medium. Off retains original fog. Changes apply immediately and preserve fog thickness |
| Cloud shadows | Session only | Enabled on Rilgar with Enhanced Shadows | Both lighting paths sample the same animated pattern. Fully sun-occluded surfaces use cascade shading. In Enhanced Developer Settings, tune travel, undulation, scale, light range and strength. Reset cloud shadows restores the level preset |
| Shadow quality | `shadow_quality` | `high` (default; `medium` on Android and Apple Silicon), `medium`, `low` | High uses 2048x2048 for the nearest sun cascade, 1024x1024 for the other cascades and 512x512 for Ratchet. Medium halves the sun map dimensions but keeps Ratchet at 512x512. Low quarters the sun map dimensions and uses 256x256 for Ratchet. Changes apply immediately, including the scrolling shadow cache |
| Shadow filtering | `shadow_filter` | `soft` (default), `fast` | How the sun's shadow edges are filtered where the opaque world is lit. Soft uses a wide kernel and blends between cascades. Fast uses four taps and one cascade at a time: harder edges at a lower cost, for weak GPUs |
| Early Lit cache quality | `early_lighting_quality` | `normal` (default), `high` | Normal uses one lighting sample per 4×4 render pixels. High uses one per 2×2. All three Enhanced presets select Normal |
| Probe normal bias | `probe_normal_bias` | `0.0` to `2.0` world units (default `0.5`) | Offsets the GI visibility receiver along the camera-facing surface normal; updates immediately |
| Probe view bias | `probe_view_bias` | `0.0` to `2.0` world units (default `0.5`) | Offsets the GI visibility receiver toward the camera; updates immediately |
| Directional light direction | `sun_direction_override`, `fill_direction_override` | `0` (default), `1` | Enhanced Developer Settings > Lighting & shadows. Restore level light direction clears the selected override and shows the level's default angles. Live overrides move that light's shadows where supported |
| Directional light azimuth and elevation | `sun_azimuth`, `fill_azimuth`, `sun_elevation`, `fill_elevation` | Azimuth `-180` to `180` degrees, elevation `-90` to `90` degrees | Azimuth `0` is +X and `90` is +Y. Elevation `90` shines straight down |
| Directional light colour | `sun_colour_override`, `sun_colour_r`, `sun_colour_g`, `sun_colour_b` and corresponding `fill_` keys | Override `0` (default) or `1`. Linear RGB channels `0.0` to `1.0` | Replaces the selected light's direct colour |
| Directional light intensity | `sun_intensity`, `fill_intensity` | `0.0` to `8.0` (default `1.0`) | Scales the level-wide direct lights independently. Fill controls appear on levels with a fill light. Baked bounce lighting keeps its baked settings |
| Directional shadow distance | `sun_shadow_distance`, `fill_shadow_distance` | `level` (default) or `16` to `1024` world units | Overrides how far the corresponding directional light casts world shadows. Clear the override in Enhanced Developer Settings to restore the level's distance |
| Transparent back faces first | `transparent_back_faces_first` | `0` (default), `1` | Experimental Enhanced Developer Settings option. Repairs closed shells and open surfaces with agreeing authored normals, then draws backs before fronts within each blended mesh material draw |
| Probe GI multiplier | `probe_gi_multiplier` | `0.0` to `5.0` (default `1.0`) | Scales baked indirect irradiance only; direct lights are unchanged |
| Nanotech orb lights | `nanotech_light` | `1` (default), `0` | Adds one point light that bobs with each nanotech cluster in Ratchet & Clank 1's Enhanced graphics |
| Orb light colour | `nanotech_light_red`, `nanotech_light_green`, `nanotech_light_blue` | Linear RGB, `0.0` to `1.0` per channel | Sets the light cast by the orbs |
| Orb light brightness and range | `nanotech_light_brightness`, `nanotech_light_range` | Brightness `0.0` to `8.0` (default `1.20`), range `0.1` to `12.0` game units (default `2.22`) | Adjust in Enhanced Settings → Lighting & shadows |
| Ambient occlusion | `gtao` | `0` (off), `1` (GTAO, default with enhanced rendering) | In Graphics > Enhanced Settings alongside GTAO settings. Adds optional contact shading from the visible world depth. Half-resolution analytic horizons by default, with edge-aware filtering; fixed samples, no temporal jitter or FSR dependency. Runs before particles and the HUD |
| GTAO quality | `gtao_quality` | `low`, `performance` (default), `quality` | Performance uses three silhouette-refinement steps; Quality uses seven for more accurate contacts and silhouettes. Low searches two directions with four samples a side whatever `gtao_slices` and `gtao_steps` say, about a third of the depth samples, for weak GPUs. Older settings files default to Performance |
| GTAO directions | `gtao_slices` | `1` to `12` (default `4`) | Number of horizon-search directions; adjustable in ImGui's GTAO settings |
| GTAO steps | `gtao_steps` | `4` to `24` (default `6`) | Depth samples per side of each direction |
| GTAO half resolution | `gtao_half_resolution` | `0` (full resolution), `1` (half resolution, default) | A faster half-resolution evaluation with edge-aware upsampling |
| GTAO hierarchical depth | `gtao_hi_z` | `0` (default), `1` | Optional min/max depth hierarchy for distant taps; close contacts, refinement and discontinuities use full-resolution depth |
| GTAO radius | `gtao_radius` | `0.05` to `8.0` (default `1.25`) | Occlusion radius in scene units |
| GTAO strength | `gtao_strength` | `0.0` to `3.0` (default `1.0`) | Multiplies indirect-light occlusion; zero leaves the picture unchanged |
| Texture filtering | `texture_filter` | `normal`, `edge-aware` (default with Enhanced Graphics) | In Graphics > Enhanced Settings, enabled by the Enhanced graphics master switch. Enlarged world textures (meshes, reflections, sky and world effects): original sampling or cached 2x edge-aware colour reconstruction with directional debanding (Vulkan compute only; OpenGL supports Normal only; other saved values use Normal there). The cache is limited to 64 MiB per texture pool and falls back to Normal when full. Alpha/cutout coverage, shadow/depth sampling, HUD text and distant mip/anisotropic filtering are unchanged |
| Anisotropic filtering | `anisotropy` | `auto` (default), `1` (`off`: trilinear), `2`, `4`, `8`, `16` | Auto uses 4x with Enhanced Graphics and Off with OpenGL or original graphics. Explicit choices are preserved across modes; the menus offer Auto first. The anisotropic filter of the world's textures is held to what the driver offers |
| Texture pack | `texture_pack` | `0`, `1` (default `1`) | Reads a texture pack from `<data>/texture_packs/<game id>/` (`rac1-pal`, `rac1-ntsc`, `rac2-ntsc`), PNGs named by the textures they replace, at any size ([TEXTURE_PACKS.md](TEXTURE_PACKS.md)). No folder, no change. Turns every texture pack on or off (the launcher's Textures switch); `--no-mods` leaves it on. Counts from the next start |
| Own texture pack | `own_texture_pack` | `0`, `1` (default `1`) | Your own pack in that folder alone. Off leaves the PCSX2 pack and mods. Counts from the next start |
| PCSX2 pack in background | `pcsx2_pack_background` | `0`, `1` (default `1`) | Reads a PCSX2 pack's pictures on another thread. The original picture shows until the new one is ready, so the game never waits for the disk. Off reads each picture when the texture first shows. Counts from the next start |
| PCSX2 pack precache | `pcsx2_pack_precache` | `0` (default), `1` | Reads a PCSX2 pack's pictures in the background at the start, smallest files first, until the cache is full (2 GB, 512 MB on Android). Uses more memory. Needs the background switch. Counts from the next start |
| Draw distance | `draw_distance` | `100` (Original), `150`, `200`, `400` (default), `0` (Unlimited) | How far mobys, ties, shrubs (and Going Commando's terrain) are drawn, in percent of the game's own distances. Original draws as far as the console, with its fades and shrub billboards. Larger steps draw farther. Unlimited draws all in view. It changes only the picture: the game still runs its mobys at the console's distances (see Active distance). What the game hides (occlusion, hidden records, other level chunks) stays hidden. Some mobys keep the game's distance at every step, because the game hides them only by distance; each game lists them with the reason in `port/game/<game>/draw_distance.tsv`. Ratchet & Clank's shrub limits need the levels exported again. On a weak GPU the default is `100` (below) |
| Active distance | `active_distance` | `match` (default), `original` | What far mobys do in the picture. The game runs mobys only near the camera, as on the console. Match plays the looping animation of the far, sleeping ones in the picture only; the game never sees it. They do not move from their place, and an animation played once (coming out of something, opening) is not played. Original shows them still |
| HDR output | `hdr` | `off` (default), `on` | Shows the game on an HDR screen without the dim, washed-out look, and lets glows and explosions go brighter than white ([HDR.md](HDR.md)). `on`: HDR whenever the screen offers it (on Android, when the system says the display is in HDR mode). Vulkan, and Metal on macOS (EDR). Turning it on from `off` needs a restart, except on Metal. Off, the picture is exactly as before |
| HDR paper white | `hdr_paper_white` | `0` (the system's SDR white, else 203), `80` to `1000` nits | How bright the game's white is in HDR. By default, the system's SDR brightness |
| HDR peak | `hdr_peak` | `0` (the display's, else 1000), `400` to `10000` nits | The brightest that glows and explosions may go, also sent to the screen as HDR metadata |
| HDR highlights | `hdr_highlights` | `0` to `100` percent (default `100`) | How much brighter than white glows get. `0` is as in SDR |
| SDR hue | `hdr_sdr_hue` | `0` (default) to `100` percent | Very bright colours take their SDR hue (orange fire, not red) |
| SDR chrominance | `hdr_sdr_chroma` | `0` (default) to `100` percent | Very bright colours take their SDR saturation |
| HDR blowout | `hdr_blowout` | `0` (default) to `100` percent | Very bright light fades to white |
| Menu size | `menu_size` | `100` (Auto, default); the menu offers `60` to `200` percent, a file may hold `50` to `250` | How large the in-game menu (desktop window and Android drawer) and its text are, in percent of the size fitted to the screen (its scale and, on a desktop, its height over 1080). Takes effect at once |
| VSync | `vsync` | `on`, `off`, `adaptive` | Whether a frame waits for the display's refresh. `adaptive` waits, but shows a frame that comes late at once (it tears) rather than a refresh later; a driver without it gives `on` |
| Frame rate | `frame_rate` | `display`, `original`, a number, `unlimited` | How many frames are drawn (section 2). The page offers 30, 60, 75, 90, 120, 144, 165, 240 and 360; a file may hold any number from 20 to 1000 |
| Frame cap | `frame_rate` | | The same key from another side: turns the cap on and moves it five frames a second at a time, for a rate the list does not have |
| Frame counter (F2) | `show_fps` | `0` (off), `1` (FPS and whole-frame time), `2` (FPS, CPU and GPU milliseconds) | F2 cycles all three modes. Whole-frame time measures completed presentation intervals, including swap and pacing waits, and agrees with FPS. CPU uses those same intervals with swap-call time removed: all intervening simulation ticks, preparation, rendering and other waits count, even when rendering is skipped. This is elapsed CPU-side time, not processor utilisation. GPU remains the sum of asynchronously measured passes; missing samples show `--`. Updates four times a second, in the game's accent colour, as the launcher and the options menu wear it |
| Frame counter place | `fps_place` | `top_left`, `top_right`, `bottom_left`, `bottom_right` | The corner of the picture the frame counter sits in. Default `top_left` |
| Low-latency frames | `low_latency_frames` | `0` (default), `1` | Draws the frames between game ticks sooner and keeps fewer finished frames waiting for the display, so the picture reacts faster. Only the timing of the picture changes, never the game's ticks. On OpenGL it can cost frames on a slow graphics card. Off by default. Drawer: Latency |
| Responsive controls | `responsive_controls` | `0` (default), `1` | Reads the pads again just before each tick, so a press reaches the game up to a tick sooner. Also turns the camera in the frames between ticks with the right stick as it is now, so a turn shows at once (see "The camera between ticks"; not at the `original` frame rate). The game's logic is unchanged, but a trick timed by feel lands about a frame earlier, so it is off by default. Replaces Responsive pad (`fresh_input`) and Responsive camera (`camera_latch`); those keys are ignored, so it starts off. Drawer: Latency |
| (Controls tab, Menu) | `menu_bar_key` | `` ` ``, `Alt`, any SDL scancode name (`F4`, `M`) | The key that opens and closes the menu, by its place on the keyboard (`` ` `` is the key under Escape on any layout); the menu says it at its foot. `Alt` counts pressed by itself (Alt+Return stays fullscreen; an Alt held through Alt+Tab does not count) |
| (none) | `texture_pack_key` | `Ctrl+F2`, any SDL scancode name, with `Ctrl+` before it when Ctrl is held | The key that shows and hides the texture pack while the controls file names no `shortcut_texture_pack`. It is changed in Controls, Hotkeys ([CONTROLS.md](CONTROLS.md#8-shortcuts)) |
| (Controls tab, Menu) | `menu_button` | `start+back` (Start and Select together), `paddle1`, `none`, any SDL gamepad button name (`misc1`) | The controller button that opens and closes it. Start+Select never reaches the game. An old `menu_bar_button = leftstick` (L3) becomes Start+Select. `paddle1` is the Steam Controller's R4 |
| Mute in background | `mute_unfocused` | `0`, `1` | Silence while another window has the keyboard |
| (Photo mode, Scene, Photo details) | `photo_metadata` | `1` (default), `0` | Each photo says how it was made: game, level, camera and settings ([PHOTO_MODE.md](PHOTO_MODE.md#photo-details)) |
| (Photo mode, Resolution) | `photo_size` | `Window` (default), `SD`, `HD`, `Full HD`, `QHD`, `4K`, `5K`, `8K` | The photo's size, by its short side ([PHOTO_MODE.md](PHOTO_MODE.md#what-enter-saves)) |
| (Photo mode, Shape) | `photo_shape` | `Picture` (default), `16:9`, `16:10`, `4:3`, `3:2`, `1:1`, `4:5`, `9:16`, `21:9`, `32:9` | The photo's shape |
| (Photo mode, File) | `photo_file` | `PNG` (default), `JPG`, `BMP`, `TGA` | The photo's file type |
| Cutscenes in 16:9 | `cutscene_widescreen` | `0` (default), `1` | Going Commando, with a picture wider than 4:3: while the game wants its letterbox bars (cutscenes, some cameras), the picture zooms to the 4:3 view's width with no bars. It changes at a camera cut, or eases when there is none. The picture only; the game's own 16:9 option stays off ([RAC2_WIDE_SCENES.md](RAC2_WIDE_SCENES.md)). `0` keeps the 4:3 bars with the wider view |
| (launcher only) Game fixes: one row each | `fix_...` | `1` (the port's fix), `0` (the console's behaviour) | What the port changes from the console that a player may switch back (section 8). Ratchet & Clank: `fix_wide_moby_effects`, `fix_wide_nanotech_orbs`, `fix_wide_liquids` |
| (F9, F10) | `volume` | `100`, `0` to `100` | How loud everything the port plays is |
| Keyboard and mouse | `kbm_<key>` | the manifest's defaults | Ratchet & Clank and Going Commando: the built-in Keyboard and mouse's binds and settings ([KEYBOARD_MOUSE.md](KEYBOARD_MOUSE.md)), `kbm_mouse_sensitivity = 1.5`, `kbm_jump = Space,MouseRight`. Written by the game's menu (Controls, Keyboard and mouse) and the launcher's Mods tab (its entry under Built in); used at once, also while the game runs. A value that cannot be read is its default |
| Touch controls: Action buttons | `touch_style` | `0` (on), `1` (off) | On: the touch pad shows action buttons with icons that follow what the game is doing (on foot, Clank, swimming, a menu; [touch_controls.h](../../port/game/common/frontend/touch_controls.h)). Off: the DualShock's buttons |
| Touch controls: Button size | `touch_scale` | `75`, `50` to `150` (percent) | The on-screen pad's size against its own ([touch_pad.h](../../port/platform/touch_pad.h)). Smaller controls sit nearer the screen's edges as well |
| Touch controls: Camera speed | `touch_camera` | `100`, `25` to `300` (percent) | How short a push of the finger on the right of the screen, from where it landed, turns the camera at full speed: 200 halves the push. Above 100%, a full sideways swipe also turns the camera faster (rac1, rac2) |
| Touch controls: Edit layout | `touch_layout` | empty, `GROUP DX DY [SIZE], ...` | How far the player moved each group, in screen heights, and its size if changed (`0.6` to `1.6`, the edit bar's "This button"): `dpad 0.0200 -0.0500 1.20, face ...`. Groups: `stick`, `dpad`, `face`, `l1`, `l2`, `r1`, `r2`, `select`, `start`, `menu`, and the action button slots `arc0` to `arc7`, `left0` to `left2`, `top0`, `top1`, `hint0` to `hint2`. Empty: nothing moved |
| (the launcher's Detailed logs) | `verbose_log` | `0`, `1` | The detailed log, as `OPENRAC_LOG=verbose` ([DEBUGGING.md](DEBUGGING.md#logs-and-traces)). Written only when on |
| (the game's own options) | `game_language`, `game_playback`, `game_music_volume`, `game_sound_volume` | the game's values | Options the game keeps in its own memory, which a console forgets at power off: Ratchet & Clank's language and its **Options, Sound** page (the playback mode, and the music and sound volumes, `0` to `1024`). Written as the game changes them, put back at the next start, and kept when a save is loaded ([rac1/host/options.c](../../port/game/rac1/host/options.c)). The language starts the game as the console's setting would (`1` English, `2` French, `3` Spanish, `4` German, `5` Italian). A file may hold any whole number from -1000000 to 1000000; a program without a window keeps none |

**Weak GPUs.** On an Adreno below 640, a Mali-G below G71, a Mali-T or
Mali-400, a PowerVR, Intel HD, UHD or Iris graphics, AMD's older integrated
Radeon (Vega 3 to 11, R2 to R7, a plain "Radeon Graphics"), or a GeForce MX or
GT, a file with no `msaa` or `draw_distance` starts with
`msaa = 1` and `draw_distance = 100`, as the console draws. A file that has the
key keeps it. Checks and tools (a hidden window, an offscreen driver) keep the
defaults. The next save writes both keys.

**Old files.** A file from before these keys loads as it did: `fullscreen = 1`
is `display_mode = borderless`; `frame_rate = 60` (and 120, 144, 240) is that
cap; and a file with no `vsync` key waits for the display only at
`frame_rate = display`, which is what that rate meant before vsync was a
setting of its own. The next save writes the new keys.

**Environment.** `OPENRAC_SOFTWARE_GL=1` runs on a software rasteriser
(section 4). `OPENRAC_GPU=integrated` leaves the choice of graphics card to
the system on Linux. For development: `OPENRAC_PACING=1` logs every frame
shown, `OPENRAC_FRAME_COST=N` where a frame's time goes (section 5),
`OPENRAC_SLOW_FRAME=MS` makes every frame that much slower.

## 2. The tick and the frames

The game's logic counts ticks, not time: a tick is one field of the
television it was written for. Since 2026-10-15 the port runs every disc in the
game's own 60 Hz mode, PAL too, so both discs tick alike (`tick_rate()`,
[speedrun/TIMING.md](speedrun/TIMING.md)); the 50 Hz figures in this section and
section 3 are from before that. What it draws is its own business:

- `original`: one frame a tick.
- anything else: frames **between** ticks as well, the camera, the mobys and
  their poses moved from the last tick's to this one's by the time each frame
  is shown (half a tick behind the game, so that the next tick is ready
  before the frame that needs it; with Vulkan's render thread, or the
  low-latency frames, no lag: their frames stop when the next tick is due,
  and with the lag they only got half way before it). `display` draws one a refresh, a number
  that many a second, `unlimited` as many as the machine manages.
- `vsync` decides only whether a frame waits for a refresh. With it off and
  `frame_rate = display`, the port's own clock keeps the display's rate.
  With it on and a cap under the display's rate, both hold: 60 frames a
  second on a 120 Hz display are every other refresh.

The game's time is kept apart from the drawing in both directions:

- **A fast machine does not speed the game up.** The tick is scheduled on a
  clock (`main.cpp`, `openrac_game_vsync`): however many frames are drawn,
  the next tick runs at its time.
- **A slow one does not slow it down.** The frame cap never sleeps in the
  tick's path (a frame not yet due is drawn between ticks, when it is).
  Without vsync, a frame that would not be finished by the next tick's time
  is not started. And a tick that comes more than a tick late is not drawn at
  all, three in a row at most: the machine shows fewer pictures, and the game
  runs at its speed. Only a machine that cannot draw one frame in four ticks
  (80 ms) slows the game, and says so in the log.

Catch-up ticks keep uploads/input but skip world pose/effect capture for unseen pictures; HUD
uploads need no full world render. Loading/menus retain complete capture. Simulation plus minimum
render work can still exceed CPU capacity and slow gameplay.

Measured in level 0 (Apple M5 Max, 120 Hz display, 640 x 480 window, 400
ticks from tick 900):

| `frame_rate`, `vsync` | Frames shown a second | Game ticks a second |
|---|---|---|
| `original` | 50.1 | 50.00 |
| `display`, on | 120.1 | 49.98 |
| `display`, off | 120.2 | 50.00 |
| `30`, off | 30.1 | 50.00 |
| `60`, off | 60.1 | 49.99 |
| `60`, on | 60.1 | 49.95 |
| `144`, off | 144.2 | 49.91 |
| `unlimited`, off | 269.4 | 50.00 |
| `display`, off, every frame 27 ms slower | 26.6 | 50.05 |
| `display`, on, every frame 27 ms slower | 24.7 | 49.95 |

With VSync on or adaptive, a numeric cap is an upper bound: a 120 FPS cap on a
60 Hz display shows at most 60 frames per second. Refresh and frame-cap limits
share one deadline, so asynchronous Vulkan presentation does not add a second
refresh-length sleep to the game tick.

How the frame cap keeps frames even:

- **VSync off, low-latency frames off, a cap above the game's tick rate**
  (for example 120 or 144): each frame has a fixed time on the screen, one cap
  frame after the last. The frame is drawn a little before that time, then
  waits for it and is shown exactly on time. The picture is drawn for that
  moment too, so the motion is even. A tick may start a few milliseconds late
  to let such a frame out first (never more than half a tick). The game's
  logic does not change. The cost is about 1-2 ms more input latency.
- **Everything else** (VSync on, low-latency frames on, a cap of 60 or less,
  Android): a frame starts at its time and is shown as soon as it is drawn.
  With VSync on the display already keeps frames even. With a cap of 60 or
  less each frame belongs to one tick and cannot start before the tick ends.
  On Android a frame is only ever shown at the next refresh.

All of these waits are precise to a few microseconds
(`port/common/precise_wait.h`). The system sleeps until just before the time
and the last bit is a short busy wait. A plain sleep can wake up a millisecond
or more late, which shows as an uneven frame.

The display's refresh rate is read when the window says it moved to another
display or the display changed mode, not polled.

### The camera between ticks

Without help, a push of the right stick shows only after a tick has read it
and the frames have caught up: a tick and a half (30 ms at 50 Hz) late, half a
tick with low-latency frames. With `responsive_controls` on (Responsive
controls), each frame between ticks turns the camera to where the game's follow
camera will be when the frame is shown. It asks the game's own camera code how
far the stick will turn it ([camera_latch.cpp](../../port/game/common/frontend/camera_latch.cpp),
[rac1/host/camera_latch.c](../../port/game/rac1/host/camera_latch.c)).
In Veldin (US, stick held right for 150 ticks) the guess was off by 0.1 degree
at most.

- **The game is untouched.** Its ticks, camera variables and trace are the same
  with the setting on and off.
- **No jump at the next tick.** The game's real camera takes over, and any small
  miss fades within a few frames. This works at any frame rate: several frames
  a tick, one (a frame cap of 60 on NTSC), or fewer
  ([latch_fade.h](../../port/game/common/frontend/latch_fade.h), tested by
  `frontend_latch_fade`).
- **Letting go.** The game's camera slows down over about 30 ticks after the
  stick is let go. The latch predicts that too, so the picture slows with it
  instead of stopping ahead and turning back.
- **Only in normal play,** with the follow camera, the stick turn not locked and
  the stick off its dead zone. Cutscenes, menus, fixed cameras, the ship and
  the vertical stick work as before.

It is off by default, because the same switch also reads the pad again before
each tick, which shifts tricks timed by feel. It changes only the frames the
port adds between ticks, which the console never drew, and only while the right
stick turns the camera.
`OPENRAC_CAMERA_LATCH_LOG=1` logs each tick's turn and the guess for it.

## 3. The game's 50 Hz / 60 Hz option

The PAL game has a "Video mode" row on this same page: 50 Hz, or 60 Hz for a
television that can show it. In the game's code
([games/rac1/decomp](../../games/rac1/decomp)):

- `InitOnce` reads the disc's region and sets `D_0015EE80` (1: PAL, 50 Hz),
  then calls `sceGsResetGraph` with video mode 3 (PAL) or 2 (NTSC).
- The row (list update `func_00221E60`, a row with flag 1) flips
  `D_0016044C`, after a confirmation dialog on the way to 60 Hz
  (`func_001FD3E8`, which goes back by itself after ten seconds).
- The title loop `func_001EBB48` sees `D_0016044C` differ from `D_0015EE80`,
  fades, makes it the mode and calls `sceGsResetGraph` again (the display
  becomes 512 x 448 from 512 x 512).
- The next level's start, `func_001E9EC8`, sets the game's **time base** from
  it with `func_002157C0`: at 60 Hz a tick is 1/60 s and the tick scale
  (`D_0015EE60`) 1.0; at 50 Hz 1/50 s and 1.2. Some 500 places read those,
  and a few lay things out by the mode (`D_0015EE80 ? 0x50 : 0x60`).

So the option changes how long a tick is, not only the picture. The port
ticked 50 times a second whatever the game had chosen: in the game's 60 Hz
mode everything ran at five sixths of its speed.

What the port does now:

1. **The row is gone.** The page's rows are the port's; the game's is not
   among them, and nothing else sets the mode. The game stays in the mode its
   disc starts in, 50 ticks a second for PAL, which is the one the
   decompilation and the port have been checked in.
2. **The tick follows the mode anyway.** `openrac_game_set_video_mode` takes
   the tick rate from the mode the game last set (60 for mode 2, 50 for mode
   3), so nothing depends on the row being absent: forcing the switch at the
   title (`OPENRAC_WRITE=300:16044C:0:3`) takes the tick from 50.00 to 60.00
   a second with it.
3. **The display's rate is the display's.** Whatever the tick, frames are
   shown at the rate section 2 describes.

A 60-tick PAL game is therefore possible (the game supports it), but it is a
different layout and time base from the one checked so far, and it would be a
setting of the port's own, not the television's. It is not offered.

## 4. The graphics card

At start the log says what draws the game:

```
graphics: Apple M5 Max (Apple), OpenGL 4.1 Metal - 91.7, GLSL 4.10
graphics: hardware context through SDL's cocoa driver; the window's buffer 8 bits a channel, depth 32, stencil 8, 0 samples, double buffered
graphics: up to 8 samples a pixel, anisotropy up to 16; the swap waits for the display
```

- **The request** is the same on every system: OpenGL 4.1, core profile,
  forward compatible (macOS gives a core context only so, and 4.1 is its
  most; Mesa and Windows' drivers give 4.1 or a later version that runs it),
  double buffered, 8 bits a channel with alpha, 24 bits of depth and 8 of
  stencil, no multisampling and no sRGB on the window's own buffer. The game
  is drawn into a frame of the port's own (which holds the samples and the
  depth) and scaled to the window. sRGB conversion is asked off and
  `GL_FRAMEBUFFER_SRGB` disabled: the renderer blends in the console's own
  colour space, as the console did.
- **Hardware first.** The context is first asked for with
  `SDL_GL_ACCELERATED_VISUAL` (WGL's full acceleration, macOS's accelerated
  pixel formats), and without the condition only if that fails.
- **A software rasteriser is refused.** If `GL_RENDERER` or `GL_VENDOR` names
  llvmpipe, softpipe, swrast, SwiftShader, Apple's software renderer, GDI
  Generic or Microsoft's basic render driver, the game's window does not
  open: the log and a message box say that OpenGL is being drawn on the CPU
  and what to do about it. `OPENRAC_SOFTWARE_GL=1` runs anyway. The headless
  checks, which draw through llvmpipe on purpose, are not held to it
  (`SoftwareRenderer::Allow`).
- **Two graphics cards.** On Windows the program exports
  `NvOptimusEnablement` and `AmdPowerXpressRequestHighPerformance`, which
  NVIDIA's and AMD's drivers read to run a program on the fast card. On Linux
  `prefer_discrete_gpu()` sets `DRI_PRIME=1` (Mesa), and NVIDIA's offload
  variables when its kernel driver is loaded, before SDL starts and only when
  the player has not set them. macOS gives an OpenGL program the discrete
  card already, and Apple silicon has one.

Checked on an Apple silicon Mac only. The Windows exports, the Linux
variables, the retry without the acceleration condition and the refusal of a
software rasteriser were not run on a machine that needs them.

## 5. Where a frame's time goes

`OPENRAC_FRAME_COST=N` logs, every N frames, what a frame cost and where:
`scene` (the tick's mobys and poses moved between ticks and sent to their
buffers, CPU), `submit` (the renderers' OpenGL calls, CPU), `gpu` (the wait
for the card to finish them; the switch calls `glFinish` so that the card's
time is not counted into a later call) and `show` (the scale to the window
and the swap).

Level 0, standing at the start, 2560 x 1920 frame, `frame_rate = unlimited`,
Apple M5 Max:

| | Before | After |
|---|---|---|
| Frames a second (`OPENRAC_PACING`, without `glFinish`) | 260 | 242 |
| A frame's cost before its swap (`OPENRAC_PACING`) | 3.44 ms | 2.99 ms |
| Time from one tick to the next: standard deviation | 1.62 ms | 0.51 ms |
| `scene` | 0.09 ms | 0.06 ms |
| `submit` | 3.0 to 3.3 ms | 2.6 to 2.9 ms |
| `gpu` | 2.1 to 3.6 ms | 3.8 to 3.9 ms |
| Draw calls, triangles | 2,069, 1,122,234 | 2,010, 1,122,234 |

Fewer frames a second at `unlimited` is meant: a frame that would run past
the next tick's time is no longer started, which is what steadied the tick.
A frame itself costs about a tenth less on the CPU. The card's work is the
same (the `gpu` figure moves between runs by more than its two columns
differ): what was fixed was real waste, but it is not where most of the time
is.

What the CPU already leaves to the GPU: skinning (the vertex shader skins
from a palette texture; the CPU only blends two ticks' joint matrices), the
lighting, the fog, instancing (one draw a class and part, whatever the
number of instances), the textures (converted once and kept; images the game
sends are cached by content).

Fixed:

- The live mobys' vertex arrays and instance buffers were deleted and made
  again every frame; a class now keeps them and only its instances are sent.
- The joint palette texture got new storage every frame; its texels are now
  sent into the storage it has.
- Every uniform was looked up by name in the driver at every use; `Shader`
  keeps the locations.
- A material's texture and uniforms are set only when they change, and
  primitives that follow one another with one material are one draw.
- A frame that shows the same picture again (the scene has arrived at the
  tick's) is not drawn.
- `SDL_GetCurrentDisplayMode` is no longer asked every 120 swaps.

Left, with what it costs:

| What | Cost | Why it is left |
|---|---|---|
| The terrain is 1,269 of the 2,010 draw calls for 28,000 triangles: one model whose primitives are a few triangles each, by material and tfrag | about 2 ms of the 3.3 ms `submit` on Apple's OpenGL (1.6 ÃƒÆ’Ã¢â‚¬Å¡Ãƒâ€šÃ‚Âµs a call) | Joining them means ordering a model's primitives by material, which changes the order coplanar faces and translucent texels are drawn in. It wants a check of every level's picture, not a blind change |
| No culling: every tie, shrub and terrain part of the level is drawn every frame, 1.1 million triangles | most of the 3 ms `gpu` at this size | The game's own visibility is not carried over yet; the world renderers in `renderer/world` replay it and are not the ones drawing |
| The mobys are drawn in three passes (solid, glow, translucent) and every part is sent in the first two | 81 draw calls here | The glow faces are told apart in the shader, not on the CPU |
| The frame is read back with `glReadPixels` when the game reads its draw buffer (a page menu opening) and scaled on the CPU | one full frame, once as a menu opens | Not per frame |
| The direct renderer sets four texture parameters before every 2D draw | not measured apart from `submit` | A sampler object per state would do it; it is in a file another branch is changing |
| `Kept`'s instance and palette vectors are copied every frame between ticks | inside `scene`, 0.07 ms | Small |

## 6. OpenGOAL and ReRAC beside OpenRAC

OpenGOAL: `goal_src/jak1/pc/pckernel-h.gc`, `pckernel-common.gc`,
`progress-pc.gc`, `goal_src/jak2/pc/progress/progress-static-pc.gc`,
`game/system/hid/display_manager.cpp`, `game/graphics/pipelines/opengl.cpp`,
`game/settings/settings.cpp`, as of its commit efb21c3e8. ReRAC:
`crates/rc-engine/src/graphics.rs`, `display.rs`, `render_settings.rs`,
`frame_pace.rs`, `crates/rc-game/src/menus/pause/port.rs`, as of a46d260.
Both are ISC licensed. Nothing of either is copied here; the HUD placement
follows ReRAC's idea and says so in
[rac1/host/hud.c](../../port/game/rac1/host/hud.c).

"Now" is this work. "Had" was there before it.

### Display

| Setting | OpenGOAL | ReRAC | OpenRAC | |
|---|---|---|---|---|
| Windowed / borderless / exclusive fullscreen | all three | borderless only | windowed and borderless | exclusive dropped again: borderless as DX12 games do it |
| Monitor | yes (not while windowed) | no | yes | **now**; with one display here, a second was not tried |
| Fullscreen resolution | the display's modes at its refresh rate | no | the desktop's (render scale sets the game's) | dropped with exclusive fullscreen |
| Game (internal) resolution | a resolution list in fullscreen | 416p to 2160p, or the window's | a scale of the window's, 50% to 200% | **now**, as a scale: one setting that stays right when the window or display changes |
| Window size remembered | yes, and its position | no | size | **now**; position **later** (SDL's own placement is kept; it needs a check that the saved place is still on a display) |
| VSync | on / off (off by itself when the display is slower than the frame rate) | always (Bevy's default) | off / on / adaptive | **now**, apart from the frame rate |
| Frame rate | 60 to 150 (Jak 1), 60 to 240 (Jak 2); the game's tick changes with it | none: 60 ticks, one a frame | original, display, 30 to 360, any number, unlimited; the tick never changes | **had** in part; **now** any number and unlimited beside vsync |
| Frame-rate counter | in its debug overlay | a line in the log | yes | **now** |
| Aspect ratio | fit, 4:3, 16:9, 16:10, 21:9, 64:27, custom | 4:3, 16:10, 16:9 | 4:3, 16:10, 16:9, 21:9, 32:9, window, custom | **had**; 32:9 and custom **now** |
| Letterbox on or off | in the file | always | always: the picture keeps its shape with bars | **never** as a switch: stretching the picture is `aspect = window` done wrong |
| HUD placement in a wide picture | pulled toward the middle by the aspect | side-anchored slots out to the frame's sides | centre or edges | **now** |
| HUD scale, sharp or smooth HUD | no | original / sharp pixels | no: the 2D layer is drawn at the frame's resolution, glyphs from a distance field | **never** (nothing to choose between) |
| Brightness, contrast | Jak 3 | no | no | **later**: a pass over the frame as it is shown |
| Auto-hide the cursor | yes | no | no | **later**, with mouse input |

### Graphics

| Setting | OpenGOAL | ReRAC | OpenRAC | |
|---|---|---|---|---|
| MSAA | 2, 4, 8, 16 | 2, 4, 8, and the game's own softening | 2, 4, 8, 16 | **now** |
| The game's own anti-aliasing blits | not applicable | "Original" | no | **later**: the port does not draw the console's two soft blits at all yet |
| Texture filtering | no (keys parsed, unused) | original / smooth / sharp (anisotropic) | trilinear, anisotropic 2 to 16 | **now**; the console's own mip rule **later**, with the world renderers that replay it |
| Level of detail | high / low / PS2, background and foreground | original / far / farther / maximum | no | **now** for ties and shrubs: Draw distance (Original: the game's tie and shrub distances; larger steps farther; Unlimited every model however far), every model at full detail |
| Shadows | Jak 2: normal / extended | on / off | no | **later**: the port has no shadow renderer yet |
| Presets | no | original / enhanced / custom | no | **later**, when there are enough graphics settings to group |
| PS2 parity switches (particles, actor visibility, envmap, hi-res sky) | yes | no | no | **never** as such: they undo OpenGOAL's own enhancements, which the port does not have |
| Renderer choice | parsed, unused | `WGPU_BACKEND` | the launcher's Settings, Advanced: Vulkan (the default), OpenGL 4.1, and on macOS Metal (`OPENRAC_GL_API`, [DEBUGGING.md](DEBUGGING.md)); not in the game's own menus | **had**, in the launcher |

### Input

| Setting | OpenGOAL | ReRAC | OpenRAC | |
|---|---|---|---|---|
| Choose the controller, port mapping | yes | first pad only | each player's controller by its id, or the next free one ([CONTROLS.md](CONTROLS.md)) | **now** |
| Rebind controller, keyboard, mouse | yes | no | the controller's buttons and sticks, chords, every game's and each game's own, in their own files and a window in the game ([CONTROLS.md](CONTROLS.md)); keys and mouse buttons for every action of the built-in Keyboard and mouse ([KEYBOARD_MOUSE.md](KEYBOARD_MOUSE.md)) | **now** |
| Stick deadzone, sensitivity | yes | fixed scale 1.33 | the game's own, and the port's per stick if set, with inversion | **now** |
| Vibration on or off | yes | no rumble | rumble as the game drives it, no switch | **later**: a row on the game's own options |
| Camera inverted, speed | its own page | the game's Camera page | the game's Camera page | **never** in the port: the game has it |
| Keyboard, mouse camera and movement | yes | mouse as right stick | raw mouse camera (rac1), mouse as right stick (rac2), WASD with walk ([KEYBOARD_MOUSE.md](KEYBOARD_MOUSE.md)) | **now** |
| Ignore the controller while unfocused | yes | no | `pad_background = 0` ([CONTROLS.md](CONTROLS.md)) | **now** |
| Controller LED, trigger effects, pressure | yes | no | no | **never** for the LED and triggers (nothing in the game drives them); pressure **later** |

### Other

| Setting | OpenGOAL | ReRAC | OpenRAC | |
|---|---|---|---|---|
| Music, effects and speech volume, mono | its own | the game's Sound page | the game's Sound page, and `volume` over everything | **had** |
| Mute in the background | no | no | yes | **now** |
| Subtitles, languages | its own pages | the game's | the game's Language page | **never** in the port: the game has it |
| Discord presence | on / off | no | the launcher's | **never** here: it is the launcher's setting |
| Speedrunner mode, cutscene skips, fast elevators | yes | no | `--skip-movies` for development | **later**, if wanted: they change the game, not the display |
| Territory | Jak 2 | no | the version built | **never** |
| The game's 50 Hz / 60 Hz mode | `video-mode` follows the frame rate | none (NTSC only) | removed (section 3) | **now** |
| Graphics card: prefer the discrete one | Windows exports | no | Windows exports, Linux variables | **now** |
| Graphics card: refuse a software rasteriser | no (the strings are logged) | no | yes | **now** |

## 7. Strafe (Ratchet & Clank)

The strafe of the later games (Going Commando's Hold L2-R2, Up Your
Arsenal's lock-strafe), which was a row of this page until 2026-10-21, is
a mod now: **lock-strafe**, in [OpenRAC/openrac-mods](https://github.com/OpenRAC/openrac-mods),
installed and switched in the launcher's Mods tab, with its mode (Lock with
weapons, or Hold L2-R2) among its settings ([MODS.md](MODS.md)). Its
README says what each mode does, how it is built from the game's own strafe
in state 0x81, and its limits. A settings file from before keeps loading;
its `strafe` (or `lock_strafe`) line is left out, and the log says so once.
The mod's `trace` setting logs what `OPENRAC_STRAFE_TRACE` did: a line each
pad report with the mode, what the strafe does, the hero's state and the
yaws.

What the port keeps for it are six hook points
([port/game/rac1-pal/libraries.tsv](../../port/game/rac1-pal/libraries.tsv),
`hook`), which run the game's own C while no mod takes them: the pad's
report into its state (`Pad_ProcessReport`), the hero's motion input
(`Hero_UpdateMotionInput`), his turn toward his move yaw
(`Hero_TurnToHeading`), his velocity along an angle
(`Hero_SetPlanarVelocity`), the follow camera's requests
(`FollowCamera_ApplyOverrides`) and his animation's advance
(`Hero_AdvanceAnimation`). Without the mod the game strafes only as the
console does.

## 8. Game fixes and the differences from the original

Players see everything the port does otherwise than the PS2 game, and a
purist can switch some of it back. One list per game holds it:
[port/game/rac1/differences.json](../../port/game/rac1/differences.json)
(another game's goes at `port/game/<game>/differences.json`). The port's
build reads it ([cmake/Differences.cmake](../../port/cmake/Differences.cmake)),
and so does the launcher ([core/src/differences.rs](../../launcher/core/src/differences.rs),
which also carries a copy for a launcher without a checkout): nothing is
written twice.

Each entry:

| Field | |
|---|---|
| `id` | lower-case words joined by hyphens: `wide-liquids` |
| `kind` | `fix`: the player may switch it back. `guard`: keeps the game from crashing where the console carried on unnoticed; shown, never switched (off would only mean the crash). `always`: a fix that is always on (a soft lock, a feature one disc lacks); listed with the game fixes, never switched. `port`: a difference that comes with being a PC program, for the record |
| `group` | a fix or an `always` only: what it is about, and the launcher's group for it. `widescreen` (Widescreen fixes: what a wide picture would lose at its sides), `hud` (HUD and menu fixes), `gameplay` (Gameplay fixes: bugs and soft locks), `limits` (Engine limits) |
| `name` | a few words. A fix's is its row in the launcher, under its group: 22 letters at most. No need to repeat the group (not "Wide-screen fires", just "Fires and smoke") |
| `discs` | the game's versions it applies to: `pal`, `ntsc`, Ratchet & Clank's `pal1` (PAL v1.00) and `jp` (NTSC-J), and Going Commando's `ntsc2` (USA v2.00). List every version whose program runs the code: the configure stops when host C reads a fix key a version it compiles into does not list |
| `original` | what the PS2 game does |
| `port` | what the port does, and why; for a fix, what off brings back |
| `setting` | a fix only: `{"key": "fix_...", "default": true}`. On is the port's fix |
| `bypassed` | a fix only, optional: `{"<disc>": "why"}`, versions not in `discs` that compile host C naming its key but never reach the read, because that disc already behaves so and its C calls the game's own function first (Going Commando's Greatest Hits fixes on `ntsc2`). The disc gets no setting and shows no row, and its configure does not stop |
| `refs` | where it is: files and docs. Shown with the launcher's developer tools on |

Write only what the code shows. A fix is:

- **a setting**: `fix_... = 1` or `0` in the settings file (section 1),
  written with the others, read at start;
- **a switch** in the launcher, under the game's **Fixes and changes**, in
  its group (closed until opened). It edits that one line of the file (it counts
  from the game's next start). The game's own menus do not list the fixes;
- **a flag** the code reads. The build writes the disc's fixes into a table
  ([fixes.h](../../port/game/common/fixes.h)); host C asks for its flag once
  and reads it through the pointer from then on, so the test costs a load:

  ```c
  static const unsigned char* fix;
  if (!fix) fix = openrac_game_fix("fix_wide_liquids");
  if (*fix) { /* the port's fix */ } else { /* the console's behaviour */ }
  ```

To add one: the entry in the file, the flag at the code it changes (off
must give the console's behaviour, exactly), and its key in
`tests/game_fixes_test.cpp` if the test should hold it to its code. The
configure refuses a file that breaks a rule (a fix without a setting or a
group, a setting on anything else, a key twice, a name too long), the
launcher's tests the same, and one whose `discs` leave out a version that compiles host
C naming its key (unless `bypassed` names that version). `game_fixes` checks that every key the rac1 host C asks
for is in the table.

Ratchet & Clank's fixes, all on by default and on every disc:

| Key | Off |
|---|---|
| `fix_wide_moby_effects` | MobyProc's "drawn" test ([render_native.c](../../port/game/rac1/host/render_native.c), [moby_view.h](../../port/game/rac1/host/moby_view.h)) against the 4:3 view: mobys near the sides of a wide picture lose their effects |
| `fix_wide_nanotech_orbs` | the nanotech cluster's sphere test ([wide_view.c](../../port/game/rac1/host/wide_view.c)) against the 4:3 view: crates near the sides lose their orb |
| `fix_wide_liquids` | the draw callback lists and the liquid grid's cull ([wide_view.c](../../port/game/rac1/host/wide_view.c)) against the 4:3 view: seas, lava and sand are missing near the sides |
| `fix_wide_air_traffic` | Kerwan's air traffic's sphere test ([wide_view.c](../../port/game/rac1/host/wide_view.c)) against the 4:3 view: the traffic stops near the sides, in view |
| `fix_wide_fires` | the smoke and fire emitter's sphere test ([wide_view.c](../../port/game/rac1/host/wide_view.c)) against the 4:3 view: fires near the sides go out |
| `fix_wide_barriers` | Orxon's energy barriers' sphere test ([wide_view.c](../../port/game/rac1/host/wide_view.c)) against the 4:3 view: a barrier near the sides vanishes |

At 4:3 none of them changes anything.

Enhanced Settings has a dedicated Motion Blur section with live controls, tooltips and a reset button.
Gameplay uses the camera rig's smoothed tracking target as its translation reference,
so Ratchet's jump does not impose his full vertical movement on the scenery. Real-time
cutscenes use normal camera-relative blur. Both modes share the controls and keep the HUD sharp.
The saved keys are `motion_blur` (default `1`) and `motion_blur_strength` (0â€“1,
default `0.5`). With FSR off it uses Native AA to obtain motion vectors; this temporarily
uses single-sample rendering. See [camera-target-relative motion blur](../../port/enhanced/fsr3/README.md#camera-target-relative-motion-blur).


Motion Blur tuning is saved with the graphics settings:

| Key | Range | Default |
|---|---|---|
| `motion_blur_quality` | `performance`, `quality` | `performance` |
| `motion_blur_radius` | 1 to 128 display pixels | 64 |
| `motion_blur_samples` | 8 to 64 | 16 |
| `motion_blur_min_motion` | 0.1 to 4 display pixels | 1 |
| `motion_blur_spread` | 0 to 1 | 0.5 |
| `motion_blur_depth_tolerance` | 0.001 to 0.05 | 0.009 |
| `motion_blur_cutscene_multiplier` | 0 to 2 | 1 |

The default preset keeps strength 0.5, with 16 samples, a 64-pixel trail cap and a
1-pixel motion threshold. It preserves prominent motion while avoiding subpixel blur
and the cost of very long trails. Existing saved custom values remain in effect;
Reset blur tuning applies the new defaults.

Longer trails and more samples increase GPU cost. The sample count is a ceiling: a trail
takes two samples a display pixel of its length, at least 8 (`motion-blur-adaptive-samples`
in docs/port/RENDER_PERF.md). Minimum motion suppresses tiny
movements; trail spread controls JFA's sideways reach; depth tolerance controls
colour gathering across depth differences. A zero cutscene multiplier disables
cutscene blur. Reset blur tuning restores these defaults and strength 0.5 while
preserving the Enabled switch.
