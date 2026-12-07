// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// raw_mouse.h on macOS: GCMouse's motion, the mouse's own counts with no pointer acceleration.
// Its handlers run on the main queue, which SDL's event pump drains, so on the window's thread;
// the sums are atomic all the same.

#include <atomic>

#include "platform/raw_mouse.h"

#import <Foundation/Foundation.h>
#import <GameController/GameController.h>

namespace openrac::platform::raw_mouse {
namespace {

// The motion summed since take() last read it, in the mouse's counts. Atomic; written by the
// handlers on the main queue, read by take().
std::atomic<float> g_dx{0.0f};
std::atomic<float> g_dy{0.0f};
// The mice that are connected and watched. Atomic, for the same two threads.
std::atomic<int> g_mice{0};
// True once start() has run. Only start() reads or writes it.
bool g_started = false;

// Adds `v` to `sum` with a compare-and-swap loop.
void add(std::atomic<float>& sum, float v) {
    float was = sum.load(std::memory_order_relaxed);

    // compare_exchange_weak reloads `was` when it fails, so the loop ends once no other add came
    // between the load and the swap.
    while (!sum.compare_exchange_weak(was, was + v, std::memory_order_relaxed)) {
    }
}

// Reads one mouse: GCMouse's y is up, SDL's (and the game's) down.
void watch(GCMouse* mouse) API_AVAILABLE(macos(11.0)) {
    GCMouseInput* input = mouse.mouseInput;

    // A mouse that reports no input has nothing to watch.
    if (input == nil) {
        return;
    }

    // GameController calls this on the main queue for each motion the mouse reports.
    input.mouseMovedHandler = ^(GCMouseInput*, float dx, float dy) {
      add(g_dx, dx);
      add(g_dy, -dy);
    };
    g_mice.fetch_add(1);
}

}  // namespace

bool start() {
    // A second call reports what the first found, and adds no second set of observers.
    if (g_started) {
        return g_mice.load() > 0;
    }

    g_started = true;

    // GCMouse is macOS 11 and later; before that there is no raw motion, and the caller keeps
    // SDL's.
    if (@available(macOS 11.0, *)) {
        @autoreleasepool {
            // Mice connected before start() send no connect notice, so they are watched here.
            for (GCMouse* mouse in [GCMouse mice]) {
                watch(mouse);
            }

            NSNotificationCenter* centre = [NSNotificationCenter defaultCenter];
            [centre addObserverForName:GCMouseDidConnectNotification
                                object:nil
                                 queue:[NSOperationQueue mainQueue]
                            // Called on the main queue when a mouse is connected.
                            usingBlock:^(NSNotification* note) {
                              watch(static_cast<GCMouse*>(note.object));
                            }];
            [centre addObserverForName:GCMouseDidDisconnectNotification
                                object:nil
                                 queue:[NSOperationQueue mainQueue]
                            // Called on the main queue when a mouse is disconnected.
                            usingBlock:^(NSNotification*) {
                              // The count never goes below zero, even for a mouse that was never
                              // watched.
                              if (g_mice.load() > 0) {
                                  g_mice.fetch_sub(1);
                              }
                            }];
        }
        return true;
    }

    return false;
}

bool active() {
    return g_mice.load() > 0;
}

void take(float& dx, float& dy) {
    dx = g_dx.exchange(0.0f);
    dy = g_dy.exchange(0.0f);
}

}  // namespace openrac::platform::raw_mouse
