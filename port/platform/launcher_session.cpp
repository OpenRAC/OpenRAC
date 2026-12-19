// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The game's side of a play the launcher started (launcher_session.h): the session read from the
// environment, the two lines the launcher reads, and the focus handed back when the player quits.

#include "platform/launcher_session.h"

#include <charconv>
#include <cstdint>
#include <format>

#include <SDL3/SDL.h>

#include "common/env.h"
#include "common/log.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <csignal>
#endif

namespace openrac::platform::launcher_session {
namespace {

// The longest id the launcher writes; a longer one is not a session of ours.
constexpr std::size_t kMaxIdLength = 64;

// What start() read and how far the session has come. The game's thread calls every function.
struct State {
    std::optional<Session> session;  // The launcher's session, when it started this run.
    std::int64_t launcher_pid = 0;   // The launcher's process, 0 when it gave none.
    int frames_shown = 0;            // Frames swapped on screen, up to kShownFrame.
    bool shown = false;              // The "shown" line was written.
    bool left = false;               // The "leaving" line was written.
};

State g_state;

// True when every byte of `id` is an ASCII letter or digit.
bool plain_id(std::string_view id) {
    // One byte that is neither a letter nor a digit makes the id foreign.
    for (const char c : id) {
        const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        const bool digit = c >= '0' && c <= '9';

        // Anything else could break the line the launcher splits on spaces.
        if (!letter && !digit) {
            return false;
        }
    }

    return true;
}

// Lets the launcher's process take the focus once this one quits.
void hand_focus_back() {
    // Without the launcher's process id there is nobody to hand the focus to.
    if (g_state.launcher_pid <= 0) {
        return;
    }
#if defined(_WIN32)
    // The foreground program may pass its right to take the foreground on; the launcher, hidden in
    // the background, has none of its own.
    if (AllowSetForegroundWindow(static_cast<DWORD>(g_state.launcher_pid)) == 0) {
        log::warn("launcher: cannot hand the focus back (error {})", GetLastError());
    }
#elif defined(__APPLE__) && !defined(OPENRAC_IOS)
    yield_activation_to(static_cast<int>(g_state.launcher_pid));
#endif
}

}  // namespace

std::optional<Session> parse(std::string_view value) {
    const std::size_t colon = value.rfind(':');

    // The form is ID:PROTOCOL, both parts present.
    if (colon == std::string_view::npos || colon == 0 || colon + 1 == value.size()) {
        return std::nullopt;
    }

    const std::string_view id = value.substr(0, colon);
    const std::string_view number = value.substr(colon + 1);

    // An id the launcher would not write is not a session.
    if (id.size() > kMaxIdLength || !plain_id(id)) {
        return std::nullopt;
    }

    int protocol = 0;

    const auto [end, error] =
        std::from_chars(number.data(), number.data() + number.size(), protocol);

    // The protocol is a whole positive number and nothing after it.
    if (error != std::errc{} || end != number.data() + number.size() || protocol <= 0) {
        return std::nullopt;
    }

    return Session{std::string(id), protocol};
}

std::string line(std::string_view event, std::string_view id) {
    return std::format("openrac-session: {} {}", event, id);
}

void start() {
    const std::optional<std::string_view> value = env::value(env::Var::Session);

    // A run the launcher did not start has no session.
    if (!value) {
        return;
    }

    std::optional<Session> session = parse(*value);

    // A session in another form, or of another protocol, is left alone: the launcher then behaves
    // as it did before sessions.
    if (!session || session->protocol != kProtocol) {
        log::warn("launcher: session '{}' is not one this game speaks", *value);
        return;
    }

    g_state.session = std::move(session);
    g_state.launcher_pid = env::integer(env::Var::LauncherPid, 0);
#if !defined(_WIN32)
    // The launcher reads stderr through a pipe. Once it is closed, a write there would end the game
    // by SIGPIPE; ignored, the write fails and the game and its log file go on. Only for the
    // launcher's plays: a tool that reads the game's output may count on the signal.
    std::signal(SIGPIPE, SIG_IGN);
#endif
}

bool active() {
    return g_state.session.has_value();
}

void frame_shown(SDL_Window* window) {
    // Once written, or with no session, there is nothing more to do each frame.
    if (g_state.shown || !g_state.session || window == nullptr) {
        return;
    }

    // A frame nobody sees does not count.
    if ((SDL_GetWindowFlags(window) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)) != 0) {
        return;
    }

    ++g_state.frames_shown;

    // The launcher hides once a frame is surely on screen.
    if (g_state.frames_shown >= kShownFrame) {
        g_state.shown = true;
        log::info("{}", line("shown", g_state.session->id));
    }
}

void leaving() {
    // Written once, and only for the launcher's session.
    if (g_state.left || !g_state.session) {
        return;
    }

    g_state.left = true;
    hand_focus_back();
    log::info("{}", line("leaving", g_state.session->id));
}

}  // namespace openrac::platform::launcher_session
