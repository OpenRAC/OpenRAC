// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Native-only diagnostic input for repeatable viewer camera, bone and gizmo interaction checks.
// The actions come from OPENRAC_KEYS, inline or from a command file that may only grow
// (debug/overlay.h).

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>

#include "common/env.h"
#include "common/log.h"
#include "debug/overlay.h"

namespace openrac::frontend::debug_overlay {
namespace {
// SDL reserves the preceding IDs for mouse events synthesized from touch and pen.
constexpr SDL_MouseID kScriptMouse = SDL_PEN_MOUSEID - 1;

// Individual modifier bits preserve the other key if left and right variants are both held.
// Returns the modifier bit of `key`; none for a key that is not a modifier.
SDL_Keymod modifier(SDL_Keycode key) {
    // One bit for each side of Alt, Shift and Ctrl.
    switch (key) {
        case SDLK_LALT:
            return SDL_KMOD_LALT;
        case SDLK_RALT:
            return SDL_KMOD_RALT;
        case SDLK_LSHIFT:
            return SDL_KMOD_LSHIFT;
        case SDLK_RSHIFT:
            return SDL_KMOD_RSHIFT;
        case SDLK_LCTRL:
            return SDL_KMOD_LCTRL;
        case SDLK_RCTRL:
            return SDL_KMOD_RCTRL;
        // Any other key changes no modifier.
        default:
            return SDL_KMOD_NONE;
    }
}

// SDL's event modifiers, rather than host keyboard state, keep synthetic Alt drags app-local.
// Pushes the key event of `input` to `window`'s queue, `down` for a press, keeping the script's
// held modifiers up to date.
void push_key(const ScriptedInput& input, SDL_WindowID window, bool down) {
    const auto mask = modifier(input.key);

    // A press adds the key's bit, a release takes it away.
    s.script_modifiers =
        SDL_Keymod(down ? (s.script_modifiers | mask) : (s.script_modifiers & ~mask));
    SDL_Event event{};

    // The event's type follows the press or release.
    event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    event.key.windowID = window;
    event.key.key = input.key;
    event.key.scancode = SDL_GetScancodeFromKey(input.key, nullptr);
    event.key.down = down;
    event.key.mod = s.script_modifiers;
    SDL_PushEvent(&event);
}

// Pushes `input`'s text to `window`'s queue as typed text (SDL_EVENT_TEXT_INPUT), as a keyboard
// types it while text input is on. The event holds a pointer to the text, which must outlive the
// event: each text pushed is kept for good (a script's are few).
void push_text(const ScriptedInput& input, SDL_WindowID window) {
    static std::deque<std::string> texts;

    texts.push_back(input.text);
    SDL_Event event{};

    event.type = SDL_EVENT_TEXT_INPUT;
    event.text.windowID = window;
    event.text.text = texts.back().c_str();
    SDL_PushEvent(&event);
}

// Motion precedes button actions, matching an ordinary click or drag inside this SDL window.
// Pushes the pointer events of `input` to `window`'s queue: a wheel turn, or a move and its
// button press, release or both.
void push_pointer(const ScriptedInput& input, SDL_WindowID window) {
    SDL_Event event{};

    // A wheel action has no position: the wheel turns `x` steps.
    if (input.action == ScriptedAction::Wheel) {
        event.type = SDL_EVENT_MOUSE_WHEEL;
        event.wheel.windowID = window;
        event.wheel.which = kScriptMouse;
        event.wheel.y = input.x;
        SDL_PushEvent(&event);
        return;
    }

    // The motion from the last scripted spot, so that a captured mouse turns too.
    static std::optional<ImVec2> last;
    // The first scripted move has no spot before it, so it moves by 0.
    const float xrel = last ? input.x - last->x : 0.0f;
    const float yrel = last ? input.y - last->y : 0.0f;

    last = ImVec2{input.x, input.y};
    s.script_pointer = ImVec2{input.x, input.y};

    // SDL's own cursor goes there too: a pushed event leaves SDL_GetMouseState where it was. Not in
    // a hidden or unfocused run, where it would move the desktop's cursor under someone else.
    if (SDL_Window* w = SDL_GetWindowFromID(window)) {
        const SDL_WindowFlags flags = SDL_GetWindowFlags(w);
        const auto hidden = env::value(env::Var::Hidden);

        // The cursor moves only in a window that is shown and has the focus, in a run that is not
        // hidden.
        if ((!hidden || hidden->empty()) && (flags & SDL_WINDOW_HIDDEN) == 0
            && (flags & SDL_WINDOW_INPUT_FOCUS) != 0) {
            SDL_WarpMouseInWindow(w, input.x, input.y);
        }
    }

    event.type = SDL_EVENT_MOUSE_MOTION;
    event.motion.windowID = window;
    event.motion.which = kScriptMouse;
    event.motion.x = input.x;
    event.motion.y = input.y;
    event.motion.xrel = xrel;
    event.motion.yrel = yrel;
    SDL_PushEvent(&event);

    // A move is the motion alone, with no button.
    if (input.action == ScriptedAction::Move) {
        return;
    }

    event = {};
    event.button.windowID = window;
    event.button.which = kScriptMouse;
    event.button.button = input.button;
    event.button.clicks = 1;
    event.button.x = input.x;
    event.button.y = input.y;
    // A release is an up event; a click and a press start with a down event.
    event.type = input.action == ScriptedAction::ButtonUp ? SDL_EVENT_MOUSE_BUTTON_UP
                                                          : SDL_EVENT_MOUSE_BUTTON_DOWN;
    event.button.down = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
    SDL_PushEvent(&event);

    // A click lets go of the button at once.
    if (input.action == ScriptedAction::Click) {
        event.type = SDL_EVENT_MOUSE_BUTTON_UP;
        event.button.down = false;
        SDL_PushEvent(&event);
    }
}

// Parse the same frame/action grammar for inline scripts and diagnostic command files.
Result<std::vector<ScriptedInput>> parse_actions(std::string_view text) {
    const std::string owned(text);
    const char* cursor = owned.c_str();
    std::vector<ScriptedInput> out;

    // One FRAME[+HELD]:ACTION pair a turn, until the text ends or an action has no comma after it.
    while (cursor && *cursor) {
        ScriptedInput input;
        // NOLINTNEXTLINE(misc-const-correctness): strtoull and strtof take a char** to write
        char* end = nullptr;

        input.frame = std::strtoull(cursor, &end, 10);

        // No digits where the frame number goes.
        if (end == cursor) {
            return unexpected(Error{"input action needs a frame number"});
        }

        // `+N` after the frame: the action comes N held pictures later, while paused there.
        if (*end == '+') {
            input.held = int(std::strtol(end + 1, &end, 10));
        }

        // The frame and its action are split by a colon.
        if (*end != ':') {
            return unexpected(Error{"input action needs FRAME:ACTION"});
        }

        const auto parsed = read_scripted_action(end + 1, input);

        // The action could not be read: its error is the script's.
        if (!parsed) {
            return unexpected(parsed.error());
        }

        out.push_back(input);

        // 8192 actions at most, so a runaway file cannot grow the list without end.
        if (out.size() > 8192) {
            return unexpected(Error{"input script exceeds 8192 actions"});
        }

        // The next pair starts after the comma the action stopped at; no comma ends the script.
        cursor = parsed.value() ? parsed.value() + 1 : nullptr;
    }

    return out;
}

// Existing commands must remain unchanged, so updating a file can never replay past clicks or
// saves.
bool same_action(const ScriptedInput& a, const ScriptedInput& b) {
    return a.frame == b.frame && a.held == b.held && a.action == b.action && a.key == b.key
           && a.button == b.button && a.x == b.x && a.y == b.y && a.text == b.text;
}

// No file polling occurs unless OPENRAC_KEYS explicitly selects a local command file.
void refresh_actions() {
    // No command file, or the last look was under 100 ms ago.
    if (s.script_file.empty() || SDL_GetTicks() < s.script_poll_at) {
        return;
    }

    // The file is looked at every 100 ms at most.
    s.script_poll_at = SDL_GetTicks() + 100;
    std::error_code error;
    const auto time = std::filesystem::last_write_time(s.script_file, error);

    // A file that cannot be read for its time, or has not changed, has nothing new.
    if (error || time == s.script_file_time) {
        return;
    }

    s.script_file_time = time;
    const auto bytes = std::filesystem::file_size(s.script_file, error);

    // A command file over 1 MB is not read.
    if (error || bytes > 1024ull * 1024) {
        log::warn("scripted input: unreadable or oversized command file");
        return;
    }

    std::ifstream file(s.script_file, std::ios::binary);

    // A present but unreadable command file is an I/O failure, not an empty replacement script.
    if (!file) {
        log::warn("scripted input: cannot read command file");
        return;
    }

    const std::string text{std::istreambuf_iterator<char>(file), {}};
    auto parsed = parse_actions(text);

    // A file that does not parse changes nothing; the actions already read stay.
    if (!parsed) {
        log::warn("scripted input: {}", parsed.error().message);
        return;
    }

    auto& actions = parsed.value();

    // The new file must start with every action already read, unchanged.
    if (actions.size() < s.script.size()
        || !std::equal(s.script.begin(), s.script.end(), actions.begin(), same_action)) {
        log::warn(
            "scripted input: command files must append actions without changing earlier entries"
        );
        return;
    }

    // Only the actions past the ones already read are added.
    s.script
        .insert(s.script.end(), actions.begin() + std::ptrdiff_t(s.script.size()), actions.end());
}

// Parse pointer verbs separately from keyboard and wheel actions.
Result<const char*> read_pointer_action(
    const char* text,
    const std::string& verb,
    std::size_t split,
    const char* comma,
    ScriptedInput& input
) {
    // A pointer verb, the action it makes and the mouse button it uses.
    struct PointerAction {
        std::string_view name;  // The verb as the script writes it.
        ScriptedAction action;  // What it does.
        std::uint8_t button;    // SDL's button number.
    };

    const std::array<PointerAction, 8> pointer{
        {{"click", ScriptedAction::Click, SDL_BUTTON_LEFT},
         {"move", ScriptedAction::Move, SDL_BUTTON_LEFT},
         {"ldown", ScriptedAction::ButtonDown, SDL_BUTTON_LEFT},
         {"lup", ScriptedAction::ButtonUp, SDL_BUTTON_LEFT},
         {"rdown", ScriptedAction::ButtonDown, SDL_BUTTON_RIGHT},
         {"rup", ScriptedAction::ButtonUp, SDL_BUTTON_RIGHT},
         {"mdown", ScriptedAction::ButtonDown, SDL_BUTTON_MIDDLE},
         {"mup", ScriptedAction::ButtonUp, SDL_BUTTON_MIDDLE}}
    };
    const auto found = std::find_if(pointer.begin(), pointer.end(), [&](const auto& value) {
        return value.name == verb;
    });

    // A pointer verb needs `@X,Y`; anything else is left for the caller to read as a key.
    if (found != pointer.end() && split != std::string::npos) {
        input.action = found->action;
        input.button = found->button;

        // NOLINTNEXTLINE(misc-const-correctness): strtoull and strtof take a char** to write
        char* end = nullptr;
        const char* coordinates = text + split + 1;

        input.x = std::strtof(coordinates, &end);

        // X must be a number followed by a comma.
        if (end == coordinates || *end != ',') {
            return unexpected(Error{"invalid pointer X coordinate"});
        }

        const char* second = end + 1;

        input.y = std::strtof(second, &end);

        // Y must be a number, ended by the text's end or the next action's comma; both finite.
        if (end == second || (*end && *end != ',') || !std::isfinite(input.x)
            || !std::isfinite(input.y)) {
            return unexpected(Error{"invalid pointer Y coordinate"});
        }

        // The comma between X and Y is inside the action, so the action ends at the next one.
        return comma ? std::strchr(comma + 1, ',') : nullptr;
    }

    return comma;
}
}  // namespace

Result<const char*> read_scripted_action(const char* text, ScriptedInput& input) {
    const char* comma = std::strchr(text, ',');
    // The action's text runs to the first comma, or to the end.
    const std::string token(text, comma ? std::size_t(comma - text) : std::strlen(text));
    const auto split = token.find('@');
    const auto verb = token.substr(0, split);

    // `text@TEXT` types TEXT (to the comma), as the keyboard does while a game's text entry is up.
    if (verb == "text" && split != std::string::npos) {
        input.action = ScriptedAction::Text;
        input.text = token.substr(split + 1);

        // Nothing to type.
        if (input.text.empty()) {
            return unexpected(Error{"text action needs text: " + token});
        }

        return comma;
    }

    // `keydown@KEY` and `keyup@KEY` press or let go of a key and leave it so.
    if (verb == "keydown" || verb == "keyup") {
        // The verb says which of the two.
        input.action = verb == "keydown" ? ScriptedAction::KeyDown : ScriptedAction::KeyUp;
        input.key = SDL_GetKeyFromName(token.substr(split + 1).c_str());

        // SDL knows no key of that name.
        if (!input.key) {
            return unexpected(Error{"unknown held key: " + token});
        }

        return comma;
    }

    // `wheel@STEPS` turns the wheel.
    if (verb == "wheel" && split != std::string::npos) {
        // NOLINTNEXTLINE(misc-const-correctness): strtoull and strtof take a char** to write
        char* end = nullptr;

        input.x = std::strtof(text + split + 1, &end);
        input.action = ScriptedAction::Wheel;

        // The steps must be a finite number, ended by the text's end or a comma.
        if (!std::isfinite(input.x) || end == text + split + 1
            || (end && *end != 0 && *end != ',')) {
            return unexpected(Error{"invalid wheel action"});
        }

        return comma;
    }

    auto pointer = read_pointer_action(text, verb, split, comma, input);

    // A pointer action, or an error reading one; Stroke left in place means it was no pointer verb.
    if (!pointer || input.action != ScriptedAction::Stroke) {
        return pointer;
    }

    input.action = ScriptedAction::Stroke;
    input.key = SDL_GetKeyFromName(token.c_str());

    // Neither an action nor a key SDL knows.
    if (!input.key) {
        return unexpected(Error{"unknown key or input action: " + token});
    }

    return comma;
}

void run_script(std::uint64_t frame, int held) {
    refresh_actions();

    // Every action not yet done whose frame and held count are due.
    for (auto& input : s.script) {
        // Rendering can skip a game tick; unheld actions are delivered at the next displayed tick.
        if (input.done || input.frame > frame || input.held != held
            || (input.held > 0 && input.frame != frame)) {
            continue;
        }

        input.done = true;
        // With no window the events go to window 0.
        const auto window = s.window ? SDL_GetWindowID(s.window) : 0;

        // Key actions: a stroke presses and lets go, keydown only presses, keyup only lets go.
        if (input.action == ScriptedAction::Stroke || input.action == ScriptedAction::KeyDown
            || input.action == ScriptedAction::KeyUp) {
            // Every key action but keyup presses.
            if (input.action != ScriptedAction::KeyUp) {
                push_key(input, window, true);
            }

            // Every key action but keydown lets go.
            if (input.action != ScriptedAction::KeyDown) {
                push_key(input, window, false);
            }
        } else if (input.action == ScriptedAction::Text) {
            push_text(input, window);
        } else {
            // The rest are pointer and wheel actions.
            push_pointer(input, window);
        }
    }
}

void release_scripted_pointer(const SDL_Event& event) {
    // The script holds no pointer: nothing to give back.
    if (!s.script_pointer) {
        return;
    }

    // Any mouse event that is not the script's own gives the pointer back to the real mouse.
    switch (event.type) {
        // A real mouse moved.
        case SDL_EVENT_MOUSE_MOTION:
            // The script's own motion keeps its pointer.
            if (event.motion.which != kScriptMouse) {
                s.script_pointer.reset();
            }

            break;
        // A real mouse button pressed or let go.
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            // The script's own buttons keep its pointer.
            if (event.button.which != kScriptMouse) {
                s.script_pointer.reset();

                // The SDL backend queues button state without updating its position.
                if (ImGui::GetCurrentContext()) {
                    ImGui::GetIO().AddMousePosEvent(event.button.x, event.button.y);
                }
            }

            break;
        // A real wheel turned.
        case SDL_EVENT_MOUSE_WHEEL:
            // The script's own wheel keeps its pointer.
            if (event.wheel.which != kScriptMouse) {
                s.script_pointer.reset();
            }

            break;
        // Other events say nothing about the mouse.
        default:
            break;
    }
}

// Keep the app-local position between scripted events until the user takes the mouse.
void refresh_scripted_pointer() {
    // Only while the script holds the pointer.
    if (s.script_pointer) {
        ImGui::GetIO().AddMousePosEvent(s.script_pointer->x, s.script_pointer->y);
    }
}

void configure_scripted_input(std::string_view text) {
    // `@PATH` names a command file, read later by refresh_actions.
    if (text.starts_with('@')) {
        s.script_file = std::string(text.substr(1));
        return;
    }

    auto parsed = parse_actions(text);

    // A script that does not parse is dropped whole, with a warning.
    if (!parsed) {
        log::warn("OPENRAC_KEYS: {}", parsed.error().message);
        return;
    }

    s.script = std::move(parsed.value());
}
}  // namespace openrac::frontend::debug_overlay
