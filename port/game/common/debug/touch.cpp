// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The debug overlay's touch handling (debug/overlay.h): whether the drawer is offered, the drawer's
// opening and shutting, and the fingers it takes as ImGui's pointer, away from the on-screen pad;
// with the drag that scrolls the drawer and the panel, and the editing of the pad's layout.

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <imgui.h>
// ImGui::ClearActiveID: a finger that scrolls lets go of what it pressed; FindHoveredWindowEx.
#include <imgui_internal.h>
#include <optional>

#include <SDL3/SDL.h>

#include "common/env.h"
#include "debug/menu_ui.h"
#include "debug/overlay.h"

namespace openrac::frontend::debug_overlay {

namespace {

// Whether a finger lands on the bar of the layout's editing.
bool on_edit_bar(const SDL_TouchFingerEvent& f) {
    SDL_Window* window = SDL_GetWindowFromID(f.windowID);
    int w = 0;
    int h = 0;

    // The bar exists only while the layout is edited; placing a finger needs its window's size.
    if (!s.touch_editing || window == nullptr || !SDL_GetWindowSize(window, &w, &h)) {
        return false;
    }

    const float x = f.x * static_cast<float>(w);
    const float y = f.y * static_cast<float>(h);

    return x >= s.bar_min.x && x <= s.bar_max.x && y >= s.bar_min.y && y <= s.bar_max.y;
}

// A finger's place in ImGui's coordinates (the window's), or none without its window.
std::optional<ImVec2> finger_point(const SDL_TouchFingerEvent& f) {
    SDL_Window* window = SDL_GetWindowFromID(f.windowID);
    int w = 0;
    int h = 0;

    // A finger whose window is gone, or whose size cannot be read, has no place.
    if (window == nullptr || !SDL_GetWindowSize(window, &w, &h)) {
        return std::nullopt;
    }

    return ImVec2(f.x * static_cast<float>(w), f.y * static_cast<float>(h));
}

// A finger, at its place in the window, as ImGui's pointer.
void pointer_at(const SDL_TouchFingerEvent& f) {
    // A finger with no window moves nothing.
    if (const std::optional<ImVec2> at = finger_point(f)) {
        ImGuiIO& io = ImGui::GetIO();

        io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
        io.AddMousePosEvent(at->x, at->y);
    }
}

// Whether one of the overlay's windows (the debug panel, an inspector) is under `at`.
bool on_overlay_window(ImVec2 at) {
    // NOLINTNEXTLINE(misc-const-correctness): FindHoveredWindowEx writes it through a pointer
    ImGuiWindow* window = nullptr;

    ImGui::FindHoveredWindowEx(at, false, &window, nullptr);
    return window != nullptr;
}

// Moves the rows of the window being drawn on by `scroll`'s glide once no finger holds them, and
// slows the glide down.
void glide(Scroll& scroll, const ImGuiIO& io) {
    // Let go: the rows glide on and slow down, as a phone's lists do, until an edge stops them.
    if (scroll.velocity == 0.0f || ImGui::IsMouseDown(0)) {
        return;
    }

    const float before = ImGui::GetScrollY();

    ImGui::SetScrollY(
        std::clamp(before + scroll.velocity * io.DeltaTime, 0.0f, ImGui::GetScrollMaxY())
    );
    // The glide loses speed at a rate of 4 a second, so it fades out in about a second.
    scroll.velocity *= std::exp(-io.DeltaTime * 4.0f);

    // A glide under 20 dp a second, or one that reached the top or the bottom, stops.
    if (std::abs(scroll.velocity) < dp(20.0f) || (before <= 0.0f && scroll.velocity < 0.0f)
        || (before >= ImGui::GetScrollMaxY() && scroll.velocity > 0.0f)) {
        scroll.velocity = 0.0f;
    }
}

// Takes a finger that lands for the drawer, the overlay's windows or photo mode; false leaves it
// to the game's on-screen pad.
bool finger_down(const SDL_TouchFingerEvent& finger, Uint32 type) {
    // SDL's mouse from a finger is not a finger; none is taken before the overlay starts.
    if (finger.touchID == SDL_MOUSE_TOUCHID || !s.initialised) {
        return false;
    }

    const ImVec2 at = finger_point(finger).value_or(ImVec2(-FLT_MAX, -FLT_MAX));

    // A notification takes a tap on it (debug/notifications.cpp).
    if (!s.menu_open && press_notification(at)) {
        s.taken.push_back(finger.fingerID);
        return true;
    }

    const bool on_bar = on_edit_bar(finger);
    // The picker's and the object viewer's windows stay with the overlay hidden: they
    // take taps as the overlay's do.
    const bool windows = s.visible || picker_enabled() || s.object_viewer.open;
    // Photo mode's bar (debug/photo_mode.cpp) takes taps as the overlay's windows do.
    const bool photo = s.photo.on && !s.menu_open;
    const bool on_photo_bar = photo && on_overlay_window(at);

    // The first finger on one of them acts as the mouse.
    if (!s.pointer_down && (s.menu_open || windows || on_bar || on_photo_bar)) {
        s.pointer = finger.fingerID;
        s.pointer_down = true;
        pointer_at(finger);
        ImGui::GetIO().AddMouseButtonEvent(0, true);
    }

    // In photo mode a finger on the picture moves the camera.
    if (photo && !on_photo_bar && !(windows && on_overlay_window(at))) {
        return photo_mode_finger(finger, type);
    }

    // The game's on-screen pad has the finger unless the menu, the editor's bar or one of
    // the overlay's windows is under it.
    if (!s.menu_open && !chat_captures(0) && !on_bar && !(windows && on_overlay_window(at))) {
        return false;
    }

    s.taken.push_back(finger.fingerID);

    return true;
}

// Moves ImGui's pointer with the finger that acts as the mouse; true for a finger the drawer or
// photo mode took.
bool finger_motion(const SDL_TouchFingerEvent& finger, Uint32 type) {
    // The finger that acts as the mouse moves ImGui's pointer.
    if (s.pointer_down && finger.fingerID == s.pointer && s.initialised) {
        pointer_at(finger);
    }

    // One of photo mode's fingers turns the view or pinches.
    if (s.photo.on && photo_mode_finger(finger, type)) {
        return true;
    }

    return std::find(s.taken.begin(), s.taken.end(), finger.fingerID) != s.taken.end();
}

// Lets go of a lifted finger; true for a finger the drawer or photo mode took.
bool finger_up(const SDL_TouchFingerEvent& finger, Uint32 type) {
    // The finger that acts as the mouse lifts: ImGui's button goes up.
    if (s.pointer_down && finger.fingerID == s.pointer && s.initialised) {
        pointer_at(finger);
        ImGuiIO& io = ImGui::GetIO();

        io.AddMouseButtonEvent(0, false);
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);  // a lifted finger hovers nothing
        s.pointer_down = false;
    }

    // One of photo mode's fingers lifted.
    if (s.photo.on && photo_mode_finger(finger, type)) {
        return true;
    }

    const auto it = std::find(s.taken.begin(), s.taken.end(), finger.fingerID);

    // A finger the drawer never took belongs to the game.
    if (it == s.taken.end()) {
        return false;
    }

    s.taken.erase(it);

    return true;
}

}  // namespace

// On mobile the drawer has the menus (debug_overlay.h); OPENRAC_DRAWER=1 elsewhere too.
bool drawer_possible() {
#if defined(__ANDROID__) || defined(OPENRAC_IOS)
    return true;
#else
    return env::flag(env::Var::Drawer);
#endif
}

// A finger dragged up or down the window being drawn scrolls it, and lets go of what it came down
// on, which is then not pressed; let go, the rows glide on (Scroll). Only a tap presses a row: a
// finger that moved further than a tap's slop before it lifted (a quick flick, too fast to be
// seen dragging), or that landed to stop the rows gliding, lets go of the row too.
void drag_scroll(Scroll& scroll) {
    const ImGuiIO& io = ImGui::GetIO();
    // How far a tap's finger may wander, in density-independent pixels.
    const float slop = dp(10.0f);

    // A finger that lands starts a new touch: no drag yet, and a fast glide it stops.
    if (ImGui::IsMouseClicked(0)) {
        // A glide faster than 60 dp a second counts as one the finger stopped.
        scroll.dragged = false;
        scroll.stopped = std::abs(scroll.velocity) > dp(60.0f);
        scroll.velocity = 0.0f;  // a finger that lands stops it
        s.slider_held = false;
    }

    // A slider the finger holds keeps the rows where they are.
    if (s.slider_held) {
        return;  // the finger moves a slider (menu_percent_slider), not the rows
    }

    // A finger lifted after a drag, or after stopping a glide, scrolled: it presses nothing.
    if (ImGui::IsMouseReleased(0) && drawer_possible()
        && (scroll.stopped || scroll.dragged || io.MouseDragMaxDistanceSqr[0] > slop * slop)) {
        ImGui::ClearActiveID();  // the rows below see no press
        scroll.stopped = false;
    }

    // A finger held on this window, moved past the slop or already dragging, scrolls it.
    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)
        && ImGui::IsMouseDown(0)
        && (scroll.dragged || std::abs(ImGui::GetMouseDragDelta(0).y) > slop)) {
        // The first frame of the drag lets go of the row the finger came down on.
        if (!scroll.dragged) {
            ImGui::ClearActiveID();
        }

        scroll.dragged = true;
        ImGui::SetScrollY(ImGui::GetScrollY() - io.MouseDelta.y);

        // The finger's speed over the last few frames, which it leaves the rows with.
        // Each frame moves the speed 0.4 of the way to this frame's, to smooth it.
        if (io.DeltaTime > 0.0f) {
            scroll.velocity += (-io.MouseDelta.y / io.DeltaTime - scroll.velocity) * 0.4f;
        }

        return;
    }

    glide(scroll, io);
}

// ---- The drawer ----

// Starts or ends the editing of the on-screen pad's layout: the menu shuts, and the game stays
// paused until it ends.
void edit_touch(bool on) {
    // Starting or ending twice in a row changes nothing.
    if (on == s.touch_editing) {
        return;
    }

    // Editing pauses the game and keeps whether it was paused, which ending gives back.
    if (on) {
        set_menu(false);
        s.keep_paused = s.paused;
        s.paused = true;
        s.held_frames = 0;
        s.bar_min = s.bar_max = ImVec2(0.0f, 0.0f);
    } else {
        s.paused = s.keep_paused;
    }

    s.touch_editing = on;
}

// The drawer's events: Back and Guide open and shut it; fingers are ImGui's pointer (the system's
// mouse made from them follows only the first finger on the screen, perhaps a thumb on a stick),
// and those that land while it is open are its own, not the on-screen pad's.
bool drawer_event(const SDL_Event& e) {
    // Each kind of event the drawer may take.
    switch (e.type) {
        // Back, the Android key, opens and shuts the drawer.
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
            // Keys other than Back go to the game.
            if (e.key.key != SDLK_AC_BACK) {
                return false;
            }

            // Back opens or shuts on its press, not its release or its repeats.
            if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) {
                // Back ends the layout's editing, as Done does.
                s.touch_editing ? edit_touch(false) : set_menu(!s.menu_open);
            }

            return true;
        // Guide opens and shuts it from a gamepad.
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            // Gamepad buttons other than Guide go to the game.
            if (e.gbutton.button != SDL_GAMEPAD_BUTTON_GUIDE) {
                return false;
            }

            // Guide ends the layout's editing, as Back does.
            s.touch_editing ? edit_touch(false) : set_menu(!s.menu_open);
            return true;
        // The mouse SDL makes from fingers is dropped: the fingers themselves are ImGui's pointer.
        case SDL_EVENT_MOUSE_MOTION:
            return e.motion.which == SDL_TOUCH_MOUSEID;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            return e.button.which == SDL_TOUCH_MOUSEID;
        case SDL_EVENT_MOUSE_WHEEL:
            return e.wheel.which == SDL_TOUCH_MOUSEID;
        // A finger lands: the drawer, the overlay's windows or photo mode may take it.
        case SDL_EVENT_FINGER_DOWN:
            return finger_down(e.tfinger, e.type);
        // A finger moves: the drawer keeps the fingers it took.
        case SDL_EVENT_FINGER_MOTION:
            return finger_motion(e.tfinger, e.type);
        // A finger lifts: the drawer lets go of it.
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED:
            return finger_up(e.tfinger, e.type);
        // Every other event goes to the game.
        default:
            return false;
    }
}

}  // namespace openrac::frontend::debug_overlay
