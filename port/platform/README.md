# platform

The port's platform layer on SDL3: what the game's Sony libraries did for the screen, the pads,
sound and time, replaced at the game's library calls
([docs/port/DESIGN.md](../../docs/port/DESIGN.md), section 2), and the system services around them
(the event pump, the graphics card and driver, the menu bar, the file browser, performance hints).
Library `openrac_platform`. It is not the replacements themselves (`scePadRead`, 989snd,
`sceGsSyncV`): those belong to the game's build and call this layer. The display's settings are the
program's ([docs/port/SETTINGS.md](../../docs/port/SETTINGS.md)).

## Interface

| Header | What it declares |
|---|---|
| `window.h` | `Platform` (SDL for the life of the program) and `Window`: an OpenGL 4.1 core, OpenGL ES 3.2 or Vulkan context (`GlApi`), windowed or borderless full screen on a chosen display, vsync on, off or adaptive, HDR output and low-latency frames; the fast graphics card of two asked for, a software rasteriser refused when the program says so, a message box when OpenGL is missing; the displays, the app's name and id, the macOS menus; SDL's offscreen driver for headless checks; an outside maker of the Vulkan instance and device, and the open context's handles |
| `launcher_session.h` | a play the launcher started ([docs/port/LAUNCHER_SESSION.md](../../docs/port/LAUNCHER_SESSION.md)): the "shown" and "leaving" lines on stderr, the focus handed back on quit, SIGPIPE ignored so a closed launcher does not end the game |
| `pump.h` | `run_pumped` and `poll_event`: the program beside the window's event pump on one thread (a fiber on Windows), so it goes on drawing while Windows holds the pump in its own loop (the window dragged by its title bar, sized, a menu open); on iOS, the GPU drained on the way to the background |
| `audio.h` | `AudioOutput`: one SDL audio stream, 48 kHz stereo signed 16-bit, pulled by a callback (on SDL's thread, or on a mixer thread of its own that keeps frames ready ahead of the device) or pushed by `queue()`; a silent device opened again; the health of the device's requests |
| `audio_ring.h` | `AudioRing`: the frames mixed ahead, between the mixer and SDL's thread, without a lock |
| `clock.h` | a monotonic clock and `FramePacer`, which holds the loop to the rate it is given (the games run at 60 Hz) |
| `pad.h` | `Pad`: one DualShock 2 as the game's pad library reports it, and the 32-byte read buffer; stick shaping |
| `input.h` | `Input`: the keyboard, the mouse and SDL's gamepads into the two pad ports, rumble, gyro aiming |
| `players.h` | which controller is which player: the two pad ports and what reads into each |
| `bindings.h` | what the player bound each of the pad's controls to, by the names the settings file and the launcher use |
| `controls_file.h` | one controls file as text, `key = value` a line ([docs/port/CONTROLS.md](../../docs/port/CONTROLS.md)) |
| `shortcut_keys.h` | a shortcut's keys as the controls file writes them |
| `key_layout.h` | the player's keyboard layout: the character each key prints, by the key's place |
| `active_device.h` | which device the player is using now, a gamepad or the keyboard and mouse |
| `menu_chord.h` | Start and Select together open the port's menu, and the game never sees the pair |
| `rumble.h` | the game's DualShock 2 motor values as rumble for a modern controller |
| `gyro.h` | gyro aiming: a controller's or a phone's gyroscope as a turn of the camera |
| `mouse_rate.h` | `MouseRate`: how fast the mouse moves now, for the frames drawn between ticks |
| `wheel_steps.h` | `WheelSteps`: the wheel's values as menu notches; a Mac touchpad's fine moves scaled down |
| `raw_mouse.h` | the mouse's own counts where SDL's captured motion is accelerated (macOS, GCMouse); nothing elsewhere |
| `touch_pad.h` | a DualShock 2 on a touch screen: sticks, d-pad, face buttons, shoulders, Select and Start |
| `touch_actions.h` | the on-screen pad's action buttons as data, by the game's situation |
| `performance_hint.h` | each frame's work and target told to Android's hint session (ADPF); nothing elsewhere |
| `gpu_driver.h` | the player's own GPU driver on Android (libadrenotools); the system's driver elsewhere |
| `display_hdr.h` | Android only: what the display says of HDR, and the window's colour mode, through GameActivity |
| `show_folder.h` | the system's file browser at a folder (a `file://` URL, Explorer, or Android's Files app) |
| `ios.h` | iOS only: the command line the game runs with, after the import screen |

`macos_app.mm` (the menu bar's name and menus) and `raw_mouse_macos.mm` are the macOS sides of
`window.h` and `raw_mouse.h`. The Android sides of `gpu_driver.h`, `display_hdr.h` and
`show_folder.h` are under `android/`, and `ios.h`'s is `ios/bootstrap.mm`.

## The pad

From public knowledge of the DualShock 2's protocol (homebrew documentation, no Sony material).
Sixteen buttons in one word, **active low** (a held button reads 0):

| Bit | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 |
|---|---|---|---|---|---|---|---|---|
| Button | Select | L3 | R3 | Start | Up | Right | Down | Left |
| **Bit** | **8** | **9** | **10** | **11** | **12** | **13** | **14** | **15** |
| Button | L2 | R2 | L1 | R1 | Triangle | Circle | Cross | Square |

Sticks are one byte per axis, 0x00 left or up, 0xFF right or down, 0x80 centred. Pressure bytes
(right, left, up, down, triangle, circle, cross, square, L1, R1, L2, R2) run from 0x00 to 0xFF.
`Pad::write_read_buffer` lays them out as libpad's read buffer: status, mode (0x79), buttons, right
then left stick, pressures. Default keys are listed in `input.h`; gamepad buttons map by position
(the bottom face button is Cross).

## Depends on

`openrac_common` (the log, the environment, HDR levels) and SDL3 (`openrac_sdl3`, from the system or
fetched by CMake: [cmake/Dependencies.cmake](../cmake/Dependencies.cmake)). `bindings.cpp` reads the
SDK's key names (`sdk/include/openrac/keys.h`). In a build with Vulkan, `window.cpp` opens the
Vulkan renderer (`renderer/vulkan/vkgl.h`). On Android, libadrenotools when it is built, and
`libandroid.so`'s performance hints, looked up at run time. On macOS, Cocoa and GameController.

## State and threads

- `Platform` owns SDL: one at a time.
- `Window` owns the SDL window and its context. The thread that opened it calls it, but for the
  Vulkan calls that say otherwise.
- `AudioOutput` is owned by its caller and called from the game's thread. The callback runs on
  SDL's audio thread or on the output's mixer thread; a silent device is opened again on a thread
  of its own. The stream is under a mutex; the counts the threads share are atomic.
- `pump.cpp` keeps the two fibers' state for the thread that made the window.
- `performance_hint.cpp` keeps one session, used by the window thread; the render thread adds
  itself under a mutex and reports its time through an atomic.
- `raw_mouse_macos.mm` sums the motion in atomics, written on the main queue.
- `gpu_driver.h`'s driver is loaded once, before SDL starts.

## Errors

`Platform::ok()` and `error()` say whether SDL started. `Window::open` and `AudioOutput::open`
return null with the reason in their `error` argument; a missing OpenGL or a refused software
rasteriser also shows a message box, unless the window is hidden. `AudioOutput::watch` returns
false with the reason while the device cannot be opened. `set_display_mode`, `set_vsync`,
`show_folder` and `raw_mouse::start` return false when they could not. The log names the graphics
card, its driver and context, the Vulkan library, the performance hint session and the GPU driver;
a Vulkan that cannot start, a software rasteriser and an unknown `OPENRAC_GL_API` are warnings.

## Configuration

The variables are described in [docs/port/DEBUGGING.md](../../docs/port/DEBUGGING.md):

- `OPENRAC_GL_API`: the kind of context (`es`, `desktop`, `vulkan`).
- `OPENRAC_VULKAN_LIBRARY`, `OPENRAC_VULKAN_VALIDATION`: macOS's Vulkan library, and the validation
  layers.
- `OPENRAC_GPU=integrated`: leaves the choice of graphics card to the system.
- `OPENRAC_GPU_DRIVER_DIR`, `OPENRAC_GPU_DRIVER_LIBRARY`, `OPENRAC_NATIVE_LIBRARY_DIR`: Android's
  GPU driver package, set by the launcher.
- `OPENRAC_SOFTWARE_GL`: runs on a software rasteriser anyway (read by the frontend, which sets
  `SoftwareRenderer`).
- `OPENRAC_ADPF_OFF`: Android without the performance hint session.
- `OPENRAC_NO_PUMP_FIBER`: Windows, the program and the pump in one loop.

The player's settings (display mode, vsync, the controls) reach this layer through the program's
settings ([docs/port/SETTINGS.md](../../docs/port/SETTINGS.md),
[docs/port/CONTROLS.md](../../docs/port/CONTROLS.md)).

## Tests

- `platform`: the pad's state and read buffer, the keyboard table, the conversions from SDL's
  ranges, the frame pacer on a fake clock, and the audio output on SDL's dummy driver.
- `bindings`: what the player bound each pad button to.
- `shortcut_keys`: a shortcut's keys as the controls file writes them.
- `show_folder`: what the desktop is given to open a folder.
- `controls`: the controls files and the store that layers them.
- `input_ports`: which gamepad plays on which port.
- `input_gyro`: gyro aiming as the input reads it from SDL's virtual gamepads.
- `rumble`: the game's motor commands as a gamepad plays them.
- `menu_chord`: Start and Select open the menu, which the game never sees.
- `active_device`: which device the player uses now.
- `gyro`: the sensor's turn into the camera's.
- `touch_pad`: the on-screen pad and its action buttons.
- `mouse_rate`: the mouse's rate that the frames between ticks carry its motion on by.
- `wheel_steps`: a wheel's notches kept, a touchpad's fine moves scaled down.

## Further reading

- [docs/port/DESIGN.md](../../docs/port/DESIGN.md), section 2: where the platform layer sits.
- [docs/port/OPENGOAL_NOTES.md](../../docs/port/OPENGOAL_NOTES.md), section 6: OpenGL 4.1 core
  everywhere, as in OpenGOAL, so macOS gets the same context as the other platforms, and the
  renderer loads its functions through the context (`Window::gl_loader`), never through SDL
  headers.
- [docs/port/CONTROLS.md](../../docs/port/CONTROLS.md): the controls files, bindings and players.
- [docs/port/KEYBOARD_MOUSE.md](../../docs/port/KEYBOARD_MOUSE.md): the captured mouse.
- [docs/port/ANDROID.md](../../docs/port/ANDROID.md), "GPU drivers": the player's own driver.
