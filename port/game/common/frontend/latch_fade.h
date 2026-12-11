// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The late camera latch's fade (frontend/camera_latch.cpp). When the latch's heading changes
// suddenly (a new tick, the latch turning on or off), the picture keeps turning at the same rate
// and the step is carried as an offset that fades within a few frames, so the picture never jumps.
// Pure arithmetic, so that tests/frontend_latch_fade_test.cpp can check it at any frame rate.

#pragma once

namespace openrac::frontend {

// a - b in radians, the short way round.
float angle_between(float a, float b);

// The fade of one latched heading: the last frame's heading, the offset carried and how fast the
// heading turns. Copyable; one per latched camera, on the thread that draws its frames.
class LatchFade {
public:
    // How fast a carried offset fades: to about a third after this long.
    static constexpr double kFadeSeconds = 0.05;
    // A bigger step is a cut (another camera, a teleport): shown at once, not carried.
    static constexpr float kCutRadians = 0.6f;

    // The heading to show for a frame drawn `since` seconds after the last one.
    // `target`: the latch's heading for this frame. `on`: the latch turned it.
    // `new_tick`: this frame shows a different tick than the last frame.
    // `tick_rate`: how fast the game's camera turned in that tick, in radians a second.
    // `enabled`: false shows `target` as it is, with nothing carried.
    //
    // Across a new tick the expected heading moves on at `tick_rate`, never at the rate the
    // picture itself turned. With one frame a tick (a frame cap at the tick rate) every frame is a
    // new tick: a rate read from the picture was zero once the carry held it still, so the picture
    // froze until the step grew into a cut and jumped.
    float frame(float target, bool on, bool new_tick, float tick_rate, double since, bool enabled);

    // A frame whose heading moves by a known amount (the mouse's turn: frontend/mouse_turn.h).
    // `expected`: where the last frame's heading is now by that move alone. Only what `target` is
    // off from it (the game turned the camera itself, a missed guess) is carried and fades: the
    // mouse's own motion shows at once, never eased. `continues`: the last frame was one of these
    // too; else nothing is known of the move, and the picture goes on as it turned.
    float frame_known(float target, float expected, bool continues, double since);

    // The offset the picture shows off its target now, in radians.
    [[nodiscard]] float carry() const { return m_carry; }

    [[nodiscard]] bool was_on() const { return m_was_on; }  // `on` of the last frame

private:
    float m_heading = 0.0f;  // the last frame's target
    float m_carry = 0.0f;    // the picture's offset from the target, fading
    float m_rate = 0.0f;     // how fast the target turns, radians a second
    bool m_was_on = false;   // `on` of the last frame
    bool m_shown = false;    // a frame was shown
};

// Whether the mouse's turn has the picture (frontend/mouse_turn.h): from a frame the mouse or the
// gyro moves in, until kRestSeconds after the last one. A gamepad player's mouse lies still, so the
// stick keeps its latch and the interpolated camera when it comes back to rest.
class MouseHold {
public:
    // How long the mouse lies still before the picture goes back to the stick's latch.
    static constexpr double kRestSeconds = 0.25;

    // A frame drawn `since` seconds after the last. `turns`: the mouse may turn the camera now.
    // `moved`: it (or the gyro) moved since the last frame.
    bool frame(bool turns, bool moved, double since);

private:
    double m_still = kRestSeconds;  // seconds since the mouse last moved
};

}  // namespace openrac::frontend
