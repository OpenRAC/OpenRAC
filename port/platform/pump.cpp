// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The event pump that pump.h declares: fibers on Windows, a plain call elsewhere, and on iOS the
// wait while the app is in the background.

#include "platform/pump.h"

#include <SDL3/SDL.h>
#if defined(OPENRAC_IOS)
#include <atomic>
#endif

#if defined(_WIN32) && !defined(OPENRAC_IOS)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#include "common/env.h"
#include "common/log.h"

namespace openrac::platform {

#if defined(_WIN32) && !defined(OPENRAC_IOS)

namespace {

// The program's stack: what the main thread's is by default.
constexpr SIZE_T kProgramStack = 8u * 1024 * 1024;

// The two fibers and what passes between them. One thread uses it: the one that made the window.
struct Pump {
    LPVOID pump_fiber = nullptr;      // The thread itself, which reads the system's events.
    LPVOID program_fiber = nullptr;   // The program's fiber.
    DWORD thread = 0;                 // The thread run_pumped was called on.
    int (*program)(void*) = nullptr;  // The program run_pumped runs.
    void* argument = nullptr;         // The program's argument.
    int result = 0;                   // The program's result, once it ends.
    bool done = false;                // True once the program has ended.
    bool pumping = false;             // True while the pump is inside SDL_PumpEvents.
    // The program was handed to from inside the pump (the system holds it in its loop), and when.
    bool held = false;
    Uint64 entered = 0;
} pump;

// While the system holds the pump, the program keeps its turn for at least this long: SDL's timer
// in that loop comes every 10 ms, so a turn of that length finds the next one due as it ends, and
// the loop never sits waiting for the timer while the game's tick is due.
constexpr Uint64 kHeldTurnNs = 10'000'000;

// The program fiber's start: runs the program, marks it done and hands back to the pump for good.
void CALLBACK program_entry(void*) {
    pump.result = pump.program(pump.argument);
    pump.done = true;
    SwitchToFiber(pump.pump_fiber);
}

// Called by SDL as each event is queued. An expose event that arrives while the pump is inside
// SDL_PumpEvents is the system's loop (or an uncovered window) asking for a frame: the program
// gets its turn, and comes back here when it next reads its events.
bool SDLCALL on_event(void*, SDL_Event* event) {
    // Only an expose while the pump itself is inside SDL_PumpEvents hands over; anywhere else the
    // program already has its turn or has ended.
    if (event->type == SDL_EVENT_WINDOW_EXPOSED && pump.pumping && !pump.done
        && GetCurrentThreadId() == pump.thread && GetCurrentFiber() == pump.pump_fiber) {
        pump.held = true;
        pump.entered = SDL_GetTicksNS();
        SwitchToFiber(pump.program_fiber);
        pump.held = false;
    }

    return true;
}

}  // namespace

int run_pumped(int (*program)(void*), void* argument) {
    pump = Pump{};
    pump.program = program;
    pump.argument = argument;
    pump.thread = GetCurrentThreadId();

    // OPENRAC_NO_PUMP_FIBER: the program and the pump in one loop, as before (for comparing).
    if (env::flag(env::Var::NoPumpFiber)) {
        return program(argument);
    }

    // The floating-point state is each fiber's own: the game sets rounding modes.
    pump.pump_fiber = IsThreadAFiber() ? GetCurrentFiber()
                                       : ConvertThreadToFiberEx(nullptr, FIBER_FLAG_FLOAT_SWITCH);

    // A thread that is not a fiber yet cannot make one, so the pump's fiber is made first.
    if (pump.pump_fiber != nullptr) {
        pump.program_fiber =
            CreateFiberEx(0, kProgramStack, FIBER_FLAG_FLOAT_SWITCH, program_entry, nullptr);
    }

    // Without a fiber the program runs in the one loop, and only the drag freezes the picture.
    if (pump.program_fiber == nullptr) {
        log::warn(
            "no fiber for the game (error {}): the picture will stand still while the window is "
            "dragged",
            static_cast<unsigned long>(GetLastError())
        );
        pump.pump_fiber = nullptr;
        return program(argument);
    }

    SDL_AddEventWatch(on_event, nullptr);

    // The pump reads the system's events, then gives the program its turn, until the program ends.
    while (!pump.done) {
        pump.pumping = true;
        SDL_PumpEvents();
        pump.pumping = false;

        // The program may have ended during the pump, from an expose's turn.
        if (!pump.done) {
            SwitchToFiber(pump.program_fiber);
        }
    }

    SDL_RemoveEventWatch(on_event, nullptr);
    DeleteFiber(pump.program_fiber);
    pump.program_fiber = nullptr;

    return pump.result;
}

void pump_events() {
    // Only the program's fiber hands over; any other caller reads the events itself.
    if (pump.program_fiber != nullptr && GetCurrentThreadId() == pump.thread
        && GetCurrentFiber() == pump.program_fiber) {
        // A turn handed over by the system's loop runs for kHeldTurnNs before the pump gets the
        // thread back.
        if (pump.held && SDL_GetTicksNS() - pump.entered < kHeldTurnNs) {
            return;  // the turn is not over: the pump reads the system's events after it
        }

        SwitchToFiber(pump.pump_fiber);  // the pump reads the system's events and hands back
    } else {
        SDL_PumpEvents();
    }
}

namespace {

// The next event, as poll_event (pump.h) returns it, before it is logged.
bool next_event(SDL_Event& event) {
    // Events already queued come first; the system is read only when the queue is empty.
    if (SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST) > 0) {
        return true;
    }

    pump_events();

    return SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST) > 0;
}

}  // namespace

#else

#if defined(OPENRAC_IOS)
namespace {
// The app's place in its lifecycle, as the lifecycle watch sees it.
struct Lifecycle {
    // True from the background notice until the foreground one. Atomic; set by the lifecycle
    // watch, read by pump_events and poll_event.
    std::atomic_bool backgrounded = false;
    // The function that drains the GPU: set by set_background_handler, called by lifecycle.
    void (*background_handler)() = nullptr;
};

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): SDL's event watch (11.4)
Lifecycle g_lifecycle;

// Called by SDL as each event is queued: drains the GPU once on the way to the background and logs
// the way back.
bool SDLCALL lifecycle(void*, SDL_Event* event) {
    // Only the first background notice drains the GPU, and only a foreground after it logs.
    if (event->type == SDL_EVENT_WILL_ENTER_BACKGROUND
        && !g_lifecycle.backgrounded.exchange(true)) {
        // No handler means there is nothing to drain.
        if (g_lifecycle.background_handler != nullptr) {
            g_lifecycle.background_handler();
        }

        log::info("iOS: rendering suspended");
    } else if (event->type == SDL_EVENT_DID_ENTER_FOREGROUND
               && g_lifecycle.backgrounded.exchange(false)) {
        log::info("iOS: rendering resumed");
    }

    return true;
}
}  // namespace

void set_background_handler(void (*handler)()) {
    SDL_RemoveEventWatch(lifecycle, nullptr);
    g_lifecycle.background_handler = handler;
    g_lifecycle.backgrounded = false;

    // A null handler leaves the watch removed.
    if (handler != nullptr) {
        SDL_AddEventWatch(lifecycle, nullptr);
    }
}
#endif

int run_pumped(int (*program)(void*), void* argument) {
    return program(argument);
}

void pump_events() {
    SDL_PumpEvents();
#if defined(OPENRAC_IOS)
    // The render worker's completion wait also pumps SDL. Once the lifecycle callback has
    // drained the GPU, keep that wait from returning to frame recording until the app resumes.
    while (g_lifecycle.backgrounded && !SDL_HasEvent(SDL_EVENT_QUIT)) {
        SDL_Delay(10);
        SDL_PumpEvents();
    }
#endif
}

namespace {

// The next event, as poll_event (pump.h) returns it, before it is logged.
bool next_event(SDL_Event& event) {
#if defined(OPENRAC_IOS)
    const bool found = SDL_PollEvent(&event);

    // While in the background, wait for the app to come back; a quit still gets through.
    while (g_lifecycle.backgrounded) {
        SDL_Event pending;

        // SDL_WaitEventTimeout's 100 ms bounds each wait, so `backgrounded` is looked at again
        // after it.
        if (SDL_WaitEventTimeout(&pending, 100) && pending.type == SDL_EVENT_QUIT) {
            event = pending;
            return true;
        }
    }

    return found;
#else
    return SDL_PollEvent(&event);
#endif
}

}  // namespace

#endif

namespace {

// True once the window was asked to close, so the quit after it can say so.
bool g_close_asked = false;

// Writes the events that end the program or take the keyboard away to the log. Without them a
// run that just stops looks the same as a silent fault, and a player who switched windows is not
// seen.
void log_window_event(const SDL_Event& event) {
    switch (event.type) {
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            g_close_asked = true;
            log::info("window: close asked (close button, Alt+F4 or another program)");
            break;
        case SDL_EVENT_QUIT:
            log::info(
                "quit: {}",
                g_close_asked ? "the window was closed"
                              : "not the window (the game itself, Ctrl+C or the system)"
            );
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            log::info("window: keyboard focus lost");
            break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            log::info("window: keyboard focus back");
            break;
        case SDL_EVENT_WINDOW_MINIMIZED:
            log::info("window: minimized");
            break;
        case SDL_EVENT_WINDOW_RESTORED:
            log::info("window: restored");
            break;
        // Every other event is not logged.
        default:
            break;
    }
}

}  // namespace

bool poll_event(SDL_Event& event) {
    // No event: nothing to log.
    if (!next_event(event)) {
        return false;
    }

    log_window_event(event);

    return true;
}

}  // namespace openrac::platform
