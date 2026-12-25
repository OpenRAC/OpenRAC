// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Owned camera-tool inputs cross the render handoff; controller state belongs to its render owner.
// The freecam, photo mode's camera and review views: what the window thread sends with each frame,
// and the camera the renderer applies (frontend/debug_camera.cpp).

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "game/common/frontend/photo_capture.h"
#include "polaris/core/renderer.h"
#include "polaris/features/scene/camera_glide.h"
#include "polaris/features/scene/fly_camera.h"

namespace openrac::frontend {
// Ordinary freecam follows its own visibility; inspection follows the live game camera.
enum class CameraDebugMode : std::uint8_t {
    FreeLook,
    CullingInspection
};

// How the view goes back to the game's camera when the freecam turns off.
enum class CameraReturn : std::uint8_t {
    Glide,  // Blends into the game's camera over `return_seconds`.
    Jump    // Switches at once.
};

// Developer-only switches, kept out of saved player graphics settings.
struct CameraDebugSettings {
    bool enabled = false;                              // Fly independently of the game camera.
    CameraDebugMode mode = CameraDebugMode::FreeLook;  // Inspection is explicitly selected.
    bool follow_local_gravity = true;
    int culling_target = 0;  // Main camera (0), or shadow cascade 1-4, nearest to farthest.
    float speed = 20;        // World units per second; Shift multiplies this by four.
    // How the view goes back to the game's camera.
    CameraReturn return_mode = CameraReturn::Glide;
    float return_seconds = 3;    // 0.5 to 5.
    float face_distance = 2.5f;  // Face the hero: units in front of him.
    float face_height = 1.0f;    // Face the hero: units above his feet, the eye and the aim.
};

// Face the hero: an eye `distance` in front of a hero at `hero` facing `yaw` (radians about Z, 0
// along +X), `height` above his feet, looking back at him at that height.
void face_hero(
    const scene::Vec3& hero,
    float yaw,
    float distance,
    float height,
    scene::Vec3& position,
    scene::Vec3& forward
);

// A requested view stays in snapshots until superseded, so dropped frames cannot lose it.
struct CameraDebugPlacement {
    // The level the view belongs to; on another level it is not applied.
    int level;
    // The eye and the direction it looks.
    scene::Vec3 position;
    scene::Vec3 forward;
    // Grows with each request; the camera moves only when it differs from the last one applied.
    std::uint64_t serial;
    std::optional<int> lighting = std::nullopt;  // Probe view override for this review session.
    bool follow_local_gravity = false;
    bool use_environment_volume = true;  // Preview the environment at the saved camera position.
};

// Photo mode's camera (debug/photo_mode.cpp): the freecam held near the hero, with its own lens.
// A photo camera's place, kept as a saved view: the eye, where it looks, and the orbit's distance
// and rise (orbit = it was orbiting then).
struct PhotoPose {
    // The eye and its direction, in radians.
    scene::Vec3 position{};
    float yaw = 0;
    float pitch = 0;
    // The orbit's distance from the pivot and its rise above it, and whether it was orbiting.
    float orbit_distance = 0;
    float orbit_height = 0;
    bool orbit = true;
    std::uint64_t serial = 0;  // the photo start it was drawn in (PhotoView::serial)
    bool limited = false;      // the limit held the camera back in that frame
    // The tangent of half the picture's field across, before the photo's zoom; 0 not known.
    float lens_tangent = 0;
};

// A pose for Ratchet from his own animations (frontend/photo_pose.h): a sequence of his class and
// a share of the way through it (0 to 1).
struct PoseChoice {
    // The animation sequence of Ratchet's class, and the share of the way through it (0 to 1).
    int sequence = 0;
    float frame = 0.0f;
};

// Photo mode's settings for one frame, sent by the window thread with each scene snapshot.
struct PhotoView {
    bool orbit = true;       // Turns round `pivot`; otherwise it flies freely.
    scene::Vec3 pivot{};     // The hero's chest when photo mode began, in game units.
    float limit = 0;         // The farthest the eye goes from `pivot`, in game units; 0 no limit.
    bool walls = true;       // The eye stays on the pivot's side of the level's walls.
    float zoom = 1;          // The game lens's focal length times this: above 1 narrows the view.
    float roll = 0;          // Radians the picture turns about the view axis, clockwise positive.
    float nearer = 0;        // Game units the eye comes nearer this frame (a two-finger pinch).
    float turn = 1;          // Turning's speed times this: below 1 sets the view finely.
    bool hide_hero = false;  // Ratchet and his shadow are left out of the picture.
    float depth_blur = 0;    // The depth blur's strength, 0 (off) to 1; eased.
    float depth_range = 0;   // The sharp part's depth, a share of the focus distance.
    std::array<float, 2> focus{0.5f, 0.5f};  // The focus point, 0 to 1 across the picture.
    std::optional<PhotoPose> go_to;  // A saved view the camera glides back to, new each go_serial.
    // Grows with each request to glide to `go_to`.
    std::uint64_t go_serial = 0;
    int shot_width = 0;                       // A photo's frame, in pixels; 0: the window's.
    int shot_height = 0;                      // Its height.
    std::optional<PhotoShot> shot;            // A large photo to take from this frame.
    std::optional<PoseChoice> pose;           // Ratchet's pose; none: the game's own.
    std::vector<std::uint32_t> hidden_mobys;  // Mobys left out of the picture, by address, sorted.
    std::uint64_t serial = 0;  // Changes on each new start, which aims the camera at the pivot.
    // Game units two dragged fingers move the eye this frame: to its right, and up.
    std::array<float, 2> pan{};
};

// Window-thread input copied into each bounded scene snapshot, including paused frames.
struct CameraDebugFrame {
    // The freecam's switches and the movement asked for this frame.
    CameraDebugSettings settings;
    scene::FlyControls controls;
    float seconds = 0;   // Display-frame elapsed time, not simulation ticks.
    bool reset = false;  // Reseed from the game's current camera on this frame.
    // The last review view asked for, if any.
    std::optional<CameraDebugPlacement> placement;
    // Display seconds since the freecam last turned off (large when it never did): the glide's
    // clock, so a slow or dropped frame cannot stall it.
    float since_off = 1e9f;
    std::optional<scene::Vec3> pivot;  // The hero's chest: a glide back swings round it.
    std::shared_ptr<const scene::CameraWalls> walls;  // The level's walls: a glide keeps out.
    std::optional<PhotoView> photo;  // Photo mode's camera while it is on (settings.enabled too).

    // Returns the lighting mode the review view asks for on `level`, or none.
    [[nodiscard]] std::optional<int> review_lighting_for(int level) const {
        // A review's lighting holds only while the freecam shows that review on this level.
        return settings.enabled && placement && placement->level == level ? placement->lighting
                                                                          : std::nullopt;
    }
};

// No SDL, ImGui or game RAM access; only the render owner updates these persistent poses.
class DebugCamera {
public:
    // Updates the displayed view and optional game culling camera; level travel resets free flight.
    // Turned off with Return: Glide, the view blends from the last freecam pose into each frame's
    // game camera; travel, a reset or turning it on again ends the glide.
    void apply(
        renderer::FrameInput& input,
        const CameraDebugFrame& frame,
        int level,
        const std::optional<scene::Vec3>& gravity_centre = std::nullopt
    );

    // The last applied view was the freecam's or part of a glide, not the game's own.
    [[nodiscard]] bool drawn() const { return m_active || m_glide.active(); }

    // Photo mode's camera as last drawn, for a saved view (any thread).
    static PhotoPose drawn_photo_pose();

    // The game's own camera's eye as last drawn, before the freecam took over (any thread).
    static std::optional<scene::Vec3> drawn_game_eye();

private:
    // Moves the fly pose for photo mode (orbit or flight, then the limit and the walls) and puts
    // its lens and tilt on `input`'s camera.
    void apply_photo(renderer::FrameInput& input, const CameraDebugFrame& frame, float seconds);

    scene::FlyCamera m_fly;      // Shared free-flight movement used by the level viewer.
    scene::CameraGlide m_glide;  // The way back to the game's camera.
    bool m_active = false;       // Whether the fly pose was initialised for this activation.
    int m_level = -1;            // Prevents stale poses from surviving level travel.
    // The serial of the review placement last applied.
    std::uint64_t m_placement_serial = 0;
    float m_orbit_distance = 0;  // Photo mode's orbit: the eye's distance from the pivot.
    float m_orbit_height = 0;    // How far the orbit's centre is raised above the pivot.
    bool m_photo_orbit = false;  // The last photo frame orbited (a switch re-aims the camera).
    std::uint64_t m_photo_serial = 0;  // The photo start the pose was aimed for.
    // The glide to a saved view: from where, to which, and how far along (1: done).
    PhotoPose m_go_from;
    PhotoPose m_go_to;
    float m_go_t = 1;
    // The `go_serial` of the glide last begun.
    std::uint64_t m_go_serial = 0;
};
}  // namespace openrac::frontend
