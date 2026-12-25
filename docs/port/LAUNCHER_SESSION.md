# Launcher session

When the launcher starts a play, the game and the launcher hand the screen to
each other. The game shows the OpenRAC logo on black first, and the launcher
hides while the game runs. Both stay two programs with two windows: nothing
is copied between them, and the game draws as it always does.

## How it works

1. The launcher sets `OPENRAC_SESSION=<id>:<protocol>` and
   `OPENRAC_LAUNCHER_PID` in the game's environment. The id is letters and
   digits. The protocol is 1.
2. The game opens its window and plays the intro: the logo fades in, stays,
   and fades out softly to black (about 1.5 s). On Windows with OpenGL, the
   GPU driver takes the screen over when a window covers it exactly, and the
   monitor can go dark meanwhile. So the intro's window is one pixel taller
   there, and becomes truly full screen once the logo is gone. It stays black
   while the game loads, and the game starts from that black. Any key, button,
   click or touch jumps to the fade out.
3. After its second frame on screen, the game writes this line on stderr:
   `openrac-session: shown <id>`. The launcher hides its window then.
4. When the player quits, the game lets the launcher take the focus and
   writes `openrac-session: leaving <id>`. The launcher shows its window.
5. If the game crashes, it writes no "leaving". The launcher shows its window
   when the game's process ends.

A shortcut's play (`--play`) has the intro too, but nobody reads its lines, so
the launcher's window stays as it is. A run without `OPENRAC_SESSION` (a
terminal, a test) has no intro and writes no lines.

While the launcher is hidden, starting it again (its shortcut, or the Dock's
icon on macOS) brings it back. A "shown" line read after the game ended
changes nothing. The intro draws no touch pad and no overlay over the logo.

## Per system

| System | Launcher hides | Focus back on quit |
| --- | --- | --- |
| Windows | window and WebView2 hidden, so the webview stops drawing | `AllowSetForegroundWindow` |
| macOS | the app is hidden | `yieldActivationToApplication` (macOS 14+) |
| Linux X11, Wayland | window hidden (never minimised: Wayland cannot bring that back) | the compositor decides |
| Android | not hidden: the game is its own task | the launcher's task comes back by itself |

With a session, on Linux and macOS, the game ignores SIGPIPE. Without that, a
closed launcher ended the game at its next log line.

## Code

- Game: `port/platform/launcher_session.h`, `port/game/common/intro.h`,
  `port/game/common/frontend/logo_intro.cpp`.
- Launcher: `launcher/core/src/session.rs`,
  `launcher/src-tauri/src/play_window.rs`.
