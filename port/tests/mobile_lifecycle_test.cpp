// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests platform/pump.h on a phone's app lifecycle: a background transition drains synchronously
// and blocks drawing until foreground returns. Expected values are counts of drains.

#include <atomic>
#include <chrono>
#include <thread>

#include <SDL3/SDL.h>

#include "platform/pump.h"
#include "tests/check.h"

namespace {
// Returns how many times the background handler ran; the handler is a plain function, so the count
// lives here.
int& drains() {
    static int count = 0;

    return count;
}

// Counts one drain; the pump calls it as the background handler.
void drain() {
    ++drains();
}
}  // namespace

// Sends the app to the background and back, with and without a handler, and counts the drains.
int main() {
    CHECK(SDL_Init(SDL_INIT_EVENTS));
    openrac::platform::set_background_handler(drain);
    SDL_Event event{};

    event.type = SDL_EVENT_WILL_ENTER_BACKGROUND;
    CHECK(SDL_PushEvent(&event));
    CHECK(drains() == 1);  // UIKit's notification must not return before the GPU is drained.
    CHECK(SDL_PushEvent(&event));
    CHECK(drains() == 1);  // Duplicate app/scene notifications must not submit more GPU work.
    std::atomic_bool resumed = false;

    // A thread brings the app back after 40 ms while the main thread waits in poll_event.
    std::thread foreground([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        SDL_Event active{};
        active.type = SDL_EVENT_DID_ENTER_FOREGROUND;
        resumed = true;
        SDL_PushEvent(&active);
    });
    openrac::platform::poll_event(event);
    CHECK(resumed);  // A frame cannot be submitted while the scene is in the background.
    foreground.join();

    event.type = SDL_EVENT_WILL_ENTER_BACKGROUND;
    resumed = false;
    CHECK(SDL_PushEvent(&event));
    CHECK(drains() == 2);
    // The same return to the foreground, this time while the main thread waits in pump_events.
    std::thread resume_during_pump([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        SDL_Event active{};
        active.type = SDL_EVENT_DID_ENTER_FOREGROUND;
        resumed = true;
        SDL_PushEvent(&active);
    });
    openrac::platform::pump_events();
    CHECK(resumed);  // A worker wait that pumps SDL must also stay paused.
    resume_during_pump.join();
    openrac::platform::set_background_handler(nullptr);
    event.type = SDL_EVENT_WILL_ENTER_BACKGROUND;
    CHECK(SDL_PushEvent(&event));
    CHECK(drains() == 2);
    openrac::platform::poll_event(event);
    SDL_Quit();

    return openrac::test::result();
}
