// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The game's side of a play the launcher started (docs/port/LAUNCHER_SESSION.md). The launcher
// names the session in OPENRAC_SESSION and reads two lines the game writes on stderr: "shown" once
// the window shows real frames (the launcher hides then), and "leaving" when the player quits (the
// launcher comes back then). Before it quits, the game hands the focus back to the launcher, which
// Windows and macOS do not let a background program take. Nothing here runs per frame past the
// "shown" line, and a run the launcher did not start writes nothing.
#pragma once

#include <optional>
#include <string>
#include <string_view>

struct SDL_Window;

namespace openrac::platform::launcher_session {

// The protocol this game speaks; the launcher ignores a session it does not know.
inline constexpr int kProtocol = 1;

// The frame that counts as shown: the first one can still wait in the compositor.
inline constexpr int kShownFrame = 2;

// A session as OPENRAC_SESSION names it ("<id>:<protocol>").
struct Session {
    std::string id;    // The launcher's id for this play: letters and digits.
    int protocol = 0;  // The protocol the launcher speaks.
};

// The session `value` names, or nothing for a value that is empty or not in the form above.
[[nodiscard]] std::optional<Session> parse(std::string_view value);

// The line the launcher reads for `event` ("shown", "leaving") in session `id`.
[[nodiscard]] std::string line(std::string_view event, std::string_view id);

// Reads the session from the environment, once, at the program's start. With a session, on Linux
// and macOS, it also keeps a closed launcher from ending the game: a write to its gone stderr pipe
// fails instead of raising SIGPIPE.
void start();

// True when the launcher started this run with a session this game speaks.
[[nodiscard]] bool active();

// Called after each frame `window` swapped. Writes the "shown" line at the kShownFrame-th frame
// the window was neither hidden nor minimised; after that, or with no session, it returns at once.
void frame_shown(SDL_Window* window);

// Called once when the player quits: writes the "leaving" line and lets the launcher take the
// focus (Windows: AllowSetForegroundWindow; macOS: yields activation). Nothing when not active.
void leaving();

#if defined(__APPLE__) && !defined(OPENRAC_IOS)
// macOS: lets the program `pid` become the active app (macos_app.mm). Nothing before macOS 14.
void yield_activation_to(int pid);
#endif

}  // namespace openrac::platform::launcher_session
