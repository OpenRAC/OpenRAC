// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Window-thread UI and input for the free camera; render jobs receive copies, not shared UI state.

#include <algorithm>
#include <cmath>
#include <utility>

#include "debug/menu_ui.h"
#include "debug/overlay.h"
#include "frontend.h"
#include "game/common/frontend/active_input.h"
#include "openrac/game_host.h"
#include "platform/input.h"

namespace openrac::frontend::debug_overlay {
namespace {
constexpr float kStickDeadZone = 0.2f;    // of a stick's travel, round
constexpr float kTriggerDeadZone = 0.1f;  // of a trigger's travel
constexpr float kPadLookRate = 900.0f;    // mouse pixels a second, right stick fully pushed
// Takes SDL's axis range of -32767 to 32767 to -1 to 1.
constexpr float kAxisScale = 1.0f / 32767.0f;

// Every connected gamepad's L3 and R3 held together (any one gamepad).
bool pad_chord_held() {
    bool held = false;
    int count = 0;

    // No list of gamepads (none, or SDL cannot give one) means no chord.
    if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
        // Stops at the first gamepad that holds both sticks down.
        for (int i = 0; i < count && !held; ++i) {
            SDL_Gamepad* pad = SDL_GetGamepadFromID(ids[i]);

            held = pad != nullptr && SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_LEFT_STICK)
                   && SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_RIGHT_STICK);
        }

        SDL_free(ids);
    }

    return held;
}

// Reads one axis `a` of `pad` as -1 to 1.
float axis(SDL_Gamepad* pad, SDL_GamepadAxis a) {
    return std::clamp(static_cast<float>(SDL_GetGamepadAxis(pad, a)) * kAxisScale, -1.0f, 1.0f);
}

// Reads one trigger as 0 to 1, with its dead zone cut off and the rest stretched to fill.
float trigger(SDL_Gamepad* pad, SDL_GamepadAxis a) {
    const float t = axis(pad, a);

    // A trigger inside its dead zone counts as let go.
    return t > kTriggerDeadZone ? (t - kTriggerDeadZone) / (1.0f - kTriggerDeadZone) : 0.0f;
}

// The gamepads fly the freecam (any of them, added up): left stick moves and strafes, right stick
// looks, R2 rises and L2 sinks, R1 held is faster and L1 held slower, as Shift and Ctrl.
void pad_controls(scene::FlyControls& c, float seconds) {
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);

    // SDL gives no list: no gamepad to read.
    if (ids == nullptr) {
        return;
    }

    float look_x = 0.0f;
    float look_y = 0.0f;

    // Every gamepad adds its sticks and triggers to the same controls.
    for (int i = 0; i < count; ++i) {
        SDL_Gamepad* pad = SDL_GetGamepadFromID(ids[i]);

        // A gamepad that went away since the list was made.
        if (pad == nullptr) {
            continue;
        }

        float mx = axis(pad, SDL_GAMEPAD_AXIS_LEFTX);
        float my = axis(pad, SDL_GAMEPAD_AXIS_LEFTY);

        scene::stick_past_dead_zone(mx, my, kStickDeadZone);
        c.sideways += mx;
        c.ahead -= my;  // SDL's sticks are positive down
        float lx = axis(pad, SDL_GAMEPAD_AXIS_RIGHTX);
        float ly = axis(pad, SDL_GAMEPAD_AXIS_RIGHTY);

        scene::stick_past_dead_zone(lx, ly, kStickDeadZone);
        // Squared for fine aim near the centre, full speed at the rim.
        const float pushed = std::sqrt(lx * lx + ly * ly);

        look_x += lx * pushed;
        look_y += ly * pushed;
        c.vertical += trigger(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)
                      - trigger(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER);

        // In photo mode the shoulders change the bar's tab; its Speed chip sets the speed.
        if (!s.photo.on) {
            c.fast = c.fast || SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
            c.slow = c.slow || SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
        }
    }

    SDL_free(ids);
    // A long frame (the window held, resumed) must not spin the view.
    // Past 0.1 s, a frame counts as 0.1 s.
    const float step = kPadLookRate * std::min(seconds, 0.1f);

    c.look_x += std::clamp(look_x, -1.0f, 1.0f) * step;
    c.look_y += std::clamp(look_y, -1.0f, 1.0f) * step;
}

// Starts the glide back to the game's camera when the freecam goes off, and fills in `result`'s
// time since then, the level's walls and the hero's chest for the glide. `now` is SDL's clock in
// nanoseconds.
void glide_back(CameraDebugFrame& result, std::uint64_t now) {
    const auto& tools = s.camera_tools;

    // The glide back to the game's camera runs on this clock (CameraDebugFrame::since_off).
    if (s.camera_was_on && !tools.enabled) {
        s.camera_off_time = now;
    }

    s.camera_was_on = tools.enabled;

    // The seconds since the freecam went off; 1e9 nanoseconds a second.
    if (s.camera_off_time != 0) {
        result.since_off = static_cast<float>(double(now - s.camera_off_time) / 1e9);
    }

    // The level's walls, read while the freecam is on, for the glide back.
    const bool gliding = !tools.enabled && tools.return_mode == CameraReturn::Glide
                         && result.since_off < tools.return_seconds;
    s.camera_gliding.store(gliding, std::memory_order_relaxed);

    // The walls are only needed while the freecam is on or gliding back.
    if (tools.enabled || gliding) {
        result.walls = camera_walls(s.level);
    }

    // While it glides back, the hero's chest: the view swings round him, not through him.
    if (gliding) {
        constexpr float kChest = 1.0f;  // units above his feet
        float hero[3]{};
        float rotation[3]{};
        std::int32_t state = 0;

        // No hero now: the glide has no pivot.
        if (openrac_game_hero != nullptr && openrac_game_hero(hero, rotation, &state) != 0) {
            result.pivot = scene::Vec3{hero[0], hero[1], hero[2] + kChest};
        }
    }
}

// Reads the fly keys (WASD, E and Q, Shift and Ctrl) and the mouse's look into `c`.
void read_fly_keys(scene::FlyControls& c) {
    const bool* keys = SDL_GetKeyboardState(nullptr);

    c.forward = keys[SDL_SCANCODE_W];
    c.back = keys[SDL_SCANCODE_S];
    c.left = keys[SDL_SCANCODE_A];
    c.right = keys[SDL_SCANCODE_D];
    c.up = keys[SDL_SCANCODE_E];
    c.down = keys[SDL_SCANCODE_Q];
    c.fast = keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_RSHIFT];
    c.slow = keys[SDL_SCANCODE_LCTRL] || keys[SDL_SCANCODE_RCTRL];
    c.look_x = s.camera_look_x;
    c.look_y = s.camera_look_y;
}

// Draws the freecam's on and off box, its mode and, for culling inspection, the camera to inspect.
void freecam_mode_rows() {
    auto& tools = s.camera_tools;
    bool on = tools.enabled;

    // The box turns the freecam on and off as the chord does.
    if (ImGui::Checkbox("Enable Freecam", &on)) {
        set_freecam_enabled(on);
    }

    int mode = static_cast<int>(tools.mode);

    // The modes in the order of CameraDebugMode.
    if (ImGui::Combo("Mode", &mode, "Free look\0Culling inspection\0")) {
        tools.mode = static_cast<CameraDebugMode>(mode);
    }

    // Culling inspection picks which camera's culling to show: the main one or a shadow cascade.
    if (tools.mode == CameraDebugMode::CullingInspection) {
        ImGui::Combo(
            "Inspect",
            &tools.culling_target,
            "Main camera\0Shadow cascade 1 (nearest)\0Shadow cascade 2\0Shadow cascade 3\0Shadow "
            "cascade 4 (farthest)\0"
        );
        ImGui::TextWrapped(
            "Culling follows the gameplay or cutscene camera. Fly aside to inspect it."
        );
        ImGui::TextWrapped("Shadow cascades require active enhanced shadows.");
    }
}

// Draws how the view goes back to the game's camera, and the Face the hero button and its place.
void freecam_return_rows() {
    auto& tools = s.camera_tools;
    int back = static_cast<int>(tools.return_mode);

    // The ways back in the order of CameraReturn.
    if (ImGui::Combo("Return", &back, "Glide\0Jump\0")) {
        tools.return_mode = static_cast<CameraReturn>(back);
    }

    // Only a glide takes time: half a second to five.
    if (tools.return_mode == CameraReturn::Glide) {
        ImGui::SliderFloat("Return time", &tools.return_seconds, .5f, 5, "%.1f s");
    }

    // With no hero the button does nothing.
    if (ImGui::Button("Face the hero")) {
        face_the_hero();
    }

    // The eye 1 to 10 units in front of the hero and 0 to 3 above his feet.
    ImGui::SliderFloat("Face distance", &tools.face_distance, 1, 10, "%.1f units");
    ImGui::SliderFloat("Face height", &tools.face_height, 0, 3, "%.2f units");
}

}  // namespace

// Routes gameplay input away from the game while the window owns a free camera.
bool free_camera_enabled() {
    return s.camera_tools.enabled;
}

bool free_camera_drawn() {
    return s.camera_tools.enabled || s.camera_gliding.load(std::memory_order_relaxed);
}

// Alt or right-click owns relative mouse capture, which SDL hides and releases with window focus.
bool camera_debug_capturing() {
    const bool typing = ImGui::GetCurrentContext() && ImGui::GetIO().WantTextInput;

    return s.camera_tools.enabled && (s.camera_alt != 0 || s.camera_right_mouse) && !typing
           && s.window && SDL_GetKeyboardFocus() == s.window;
}

// Modifier releases and focus loss relinquish capture even when UI controls consume them.
void camera_debug_event(const SDL_Event& event) {
    // With the freecam off, or the window unfocused, nothing is held or captured.
    if (!s.camera_tools.enabled || event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
        s.camera_alt = 0;
        s.camera_right_mouse = false;
        s.camera_look_x = s.camera_look_y = 0;
        return;
    }

    const bool key_event = event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP;

    // Releasing either input must preserve capture while the other remains held.
    if ((event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_UP)
        && event.button.button == SDL_BUTTON_RIGHT) {
        s.camera_right_mouse = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        return;
    }

    // Each Alt key has its own bit, so letting go of one keeps the other's hold.
    if (key_event && (event.key.key == SDLK_LALT || event.key.key == SDLK_RALT)) {
        // Left Alt is bit 1, right Alt bit 2.
        const unsigned bit = event.key.key == SDLK_LALT ? 1u : 2u;

        // A release clears the key's bit, a press sets it.
        if (event.type == SDL_EVENT_KEY_UP) {
            s.camera_alt &= ~bit;
        } else {
            s.camera_alt |= bit;
        }

        return;
    }

    // Captured look takes precedence over UI hover, but never over focus or text entry.
    if (event.type == SDL_EVENT_MOUSE_MOTION && camera_debug_capturing()
        && SDL_GetWindowRelativeMouseMode(s.window)) {
        s.camera_look_x += event.motion.xrel;
        s.camera_look_y += event.motion.yrel;
    }
}

void place_review_camera(
    int level, scene::Vec3 position, scene::Vec3 forward, std::optional<int> lighting
) {
    // A new view of the same level keeps the lighting the last review chose, unless one is given.
    if (!lighting && s.camera_tools.enabled && s.review_placement
        && s.review_placement->level == level) {
        lighting = s.review_placement->lighting;
    }

    set_freecam_enabled(true);
    s.camera_tools.mode = CameraDebugMode::FreeLook;
    s.review_placement =
        CameraDebugPlacement{level, position, forward, ++s.review_placement_serial, lighting};
}

// The same framing on any planet of either game: the hero's position and yaw (the game's own
// rotation z) and the two Face the hero settings. The left stick then moves the hero.
bool face_the_hero() {
    scene::Vec3 eye{};
    scene::Vec3 forward{};

    // No hero to face.
    if (!hero_face(s.camera_tools.face_distance, s.camera_tools.face_height, eye, forward)) {
        return false;
    }

    place_review_camera(s.level, eye, forward);
    s.review_placement->follow_local_gravity = true;

    return true;
}

bool hero_face(float distance, float height, scene::Vec3& eye, scene::Vec3& forward) {
    float position[3]{};
    float rotation[3]{};
    std::int32_t state = 0;

    // No hero now (a loading screen).
    if (openrac_game_hero == nullptr || openrac_game_hero(position, rotation, &state) == 0) {
        return false;
    }

    face_hero({position[0], position[1], position[2]}, rotation[2], distance, height, eye, forward);

    return true;
}

void set_freecam_enabled(bool enabled) {
    s.camera_tools.enabled = enabled;

    // A review view lasts only while the freecam is on.
    if (!enabled) {
        s.review_placement.reset();
    }
}

void exit_freecam() {
    set_freecam_enabled(false);
    auto& tools = s.camera_tools;
    const CameraDebugSettings kept = tools;

    // Everything back to its start but the return and Face the hero settings, which stay.
    tools = {};
    tools.return_mode = kept.return_mode;
    tools.return_seconds = kept.return_seconds;
    tools.face_distance = kept.face_distance;
    tools.face_height = kept.face_height;
    s.camera_alt = 0;
    s.camera_right_mouse = false;
}

void release_review_camera() {
    exit_freecam();
}

// L3+R3 on a gamepad turns freecam on (developer mode only, so a player's stray press does
// not) and off. Checked where the window samples the freecam and before the game reads its pad,
// so whichever comes first in a frame sees it. What is held then (L3 and R3 too) is held back from
// the game until let go: R3 opens the map, L3 shows the health and bolts. R3 alone reaches
// the game as before, with no wait, so an R3 pressed a frame before L3 still opens the map.
void camera_pad_chord() {
    // A player's game (no developer mode, no freecam) reads nothing more; photo mode has its own
    // buttons and leaves with East.
    if ((!s.developer && !s.camera_tools.enabled) || s.photo.on) {
        s.camera_pad_chord = false;
        return;
    }

    const bool focused = s.window && SDL_GetKeyboardFocus() == s.window;
    // The menu's own button may be L3 or R3: its press opened the menu, the chord closes it.
    const SDL_GamepadButton menu = menu_bar_button();

    const bool menu_ours =
        menu == SDL_GAMEPAD_BUTTON_LEFT_STICK || menu == SDL_GAMEPAD_BUTTON_RIGHT_STICK;
    const bool chord = focused && (!s.menu_open || menu_ours) && pad_chord_held();

    // The chord acts once, on the frame it is first held.
    if (chord && !s.camera_pad_chord) {
        // The open menu closes first.
        if (s.menu_open) {
            set_menu(false);  // holds back what is held, as below
        }

        // hidden: Photo mode waits for a later release; the freecam is back until then.
        // if (s.camera_tools.enabled) {
        //     exit_freecam();
        // } else {
        //     enter_photo_mode();
        // }
        // hidden end
        set_freecam_enabled(!s.camera_tools.enabled);

        // The buttons held now stay away from the game until they are let go.
        if (platform::Input* input = frontend::input()) {
            input->hold_back_held();
            input->refresh_pads();  // the pads already read this frame held the chord
        }

        notify({
            .id = "freecam",
            // The card says which way the chord switched, and how to switch back.
            .title = s.camera_tools.enabled ? "Freecam on" : "Freecam off",
            .text = s.camera_tools.enabled ? "L3+R3 gives the view back to the game." : "",
            .seconds = 2.0,
        });
    }

    s.camera_pad_chord = chord;
}

// Samples the display clock and controls once before the scene handoff.
CameraDebugFrame camera_debug_frame() {
    CameraDebugFrame result;
    const bool focused = s.window && SDL_GetKeyboardFocus() == s.window;
    const bool typing = ImGui::GetCurrentContext() && ImGui::GetIO().WantTextInput;

    camera_pad_chord();
    // Photo mode's camera, which also sets the fly speed its bar picked.
    result.photo = photo_view();
    const auto& tools = s.camera_tools;

    result.settings = tools;

    result.reset = std::exchange(s.camera_reset, false);
    // Reset and level travel end the review and its lighting override.
    if (s.review_placement && (result.reset || s.review_placement->level != s.level)) {
        s.review_placement.reset();
    }

    result.placement = s.review_placement;
    const auto now = SDL_GetTicksNS();

    glide_back(result, now);

    // Ordinary player frames do not sample extra input or update a developer camera clock.
    if (!result.settings.enabled && !result.reset) {
        s.camera_time = 0;
        return result;
    }

    // The seconds since the last sampled frame; the first frame counts as 0.
    result.seconds = s.camera_time ? static_cast<float>(double(now - s.camera_time) / 1e9) : 0;
    s.camera_time = now;

    // Inactive windows and UI text entry must never move the fly camera.
    if (result.settings.enabled && focused && !typing) {
        auto& c = result.controls;

        read_fly_keys(c);

        // The gamepads move the menu's rows while it is open, not the camera.
        if (!s.menu_open) {
            pad_controls(c, result.seconds);
        }
    }

    s.camera_look_x = s.camera_look_y = 0;

    return result;
}

// Shares transient developer switches between the menu and renderer panel.
void camera_tools_controls() {
    auto& tools = s.camera_tools;

    freecam_mode_rows();
    ImGui::Checkbox("Follow local gravity on spherical worlds", &tools.follow_local_gravity);

    // The fly speed runs from 1 to 200 game units a second.
    ImGui::SliderFloat("Fly speed", &tools.speed, 1, 200, "%.0f units/s");

    // The reset is taken on the next sampled frame.
    if (ImGui::Button("Reset to game camera")) {
        s.camera_reset = true;
    }

    ImGui::SameLine();

    // Exit also puts the fly settings back.
    if (ImGui::Button("Exit Freecam")) {
        exit_freecam();
    }

    freecam_return_rows();
    ImGui::TextWrapped(
        "W/S follow the view, A/D strafe, E up, Q down, Shift faster, Ctrl slower. Hold Alt or "
        "right-click to look (cursor hidden). F5 pauses the game; freecam still moves."
    );
    ImGui::TextWrapped("On a spherical world, W/A/S/D move around it and E/Q change altitude.");
    ImGui::TextWrapped(
        "Gamepad: left stick moves, right stick looks, R2 up, L2 down, R1 faster, L1 slower. "
        "L3+R3 turns freecam off (and on, in developer mode)."
    );

    // The colours of culling inspection's lines.
    if (tools.mode == CameraDebugMode::CullingInspection) {
        ImGui::TextWrapped(
            "Yellow: culling frustum. Shadow maps: red, green, blue, purple (near to far). Objects "
            "not submitted by the game cannot be revealed here."
        );
    }
}
}  // namespace openrac::frontend::debug_overlay
