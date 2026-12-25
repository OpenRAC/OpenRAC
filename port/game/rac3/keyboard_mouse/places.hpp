// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Where Up Your Arsenal is, as its keyboard and mouse sees it: the on-screen pad's context
// (game/rac3-pal/host/touch.c) as one of the keyboard and mouse's contexts (kbm.hpp), and where
// the weapon keys count. Pure, for the tests.

#pragma once

#include <cstdint>
#include <string_view>

#include "game/common/keyboard_mouse/kbm.hpp"

namespace kbm3 {

// The touch context's name ("foot", "menu", ...; null for none) as a context: everything that
// moves the hero, a vehicle or the view is Play (the Hacker's puzzle too: the left stick turns it
// and Cross shoots), the title and the pause menu Menu, a vendor Vendor, a dialog Dialog, anything
// else (a scene, a movie, a load) Cutscene.
inline kbm::Context context_of(const char* touch) {
    return kbm::touch_context(
        touch,
        {"foot",
         "foot_strafe",
         "swim",
         "grind",
         "default",
         "clank",
         "giant_clank",
         "disguise",
         "vidcomic",
         "turboslider",
         "hovership",
         "gunner",
         "turret",
         "look_around",
         "hacker"},
        {"front_end", "menu", "map"}
    );
}

// Whether Ratchet is on foot (third person, lock-strafe or first person): where the weapon keys
// take an item.
inline bool on_foot(const char* touch) {
    const std::string_view c = touch != nullptr ? touch : "";

    return c == "foot" || c == "foot_strafe";
}

// Whether the player is in a vehicle or at a turret, whose gun the right stick turns.
inline bool in_vehicle(const char* touch) {
    const std::string_view c = touch != nullptr ? touch : "";

    return c == "hovership" || c == "gunner" || c == "turret" || c == "turboslider";
}

// Whether Ratchet strafes: on foot in lock-strafe or first person.
inline bool strafes(const char* touch) {
    return touch != nullptr && std::string_view(touch) == "foot_strafe";
}

// Lock-strafe and first person ("foot_strafe") move the shoulder buttons' jobs: L1 jumps and R1
// fires there, L2 looks and R2 crouches, and the hero always strafes. The pad's buttons for the
// actions `held`, so that each key keeps its job.
inline std::uint16_t foot_strafe_buttons(kbm::ActionSet held) {
    using kbm::Action;
    const kbm::ActionSet moved = kbm::bit(Action::Crouch) | kbm::bit(Action::FirstPerson)
                                 | kbm::bit(Action::Aim) | kbm::bit(Action::Strafe);
    const std::uint16_t rest = kbm::play_buttons(held & ~moved, false);

    return static_cast<std::uint16_t>(
        rest | kbm::press_if(kbm::holds(held, Action::Crouch), kbm::kR2)
        | kbm::press_if(
            kbm::holds(held, Action::FirstPerson) || kbm::holds(held, Action::Aim), kbm::kL2
        )
    );
}

// Vehicles and the turret have jobs of their own for the buttons. The pad's buttons for the actions
// `held` there (`touch`): the Turboslider drives by the movement keys (Cross and Square) and slides
// with Jump (L1), the Hovership goes down with Crouch (Square), and Crouch never fires (R1).
inline std::uint16_t vehicle_buttons(const char* touch, kbm::ActionSet held) {
    using kbm::Action;
    const std::string_view c = touch != nullptr ? touch : "";
    const bool crouch = kbm::holds(held, Action::Crouch);
    const bool jump = kbm::holds(held, Action::Jump);

    held &= ~kbm::bit(Action::Crouch);

    // Every pedal has its key, and Space is the slide.
    if (c == "turboslider") {
        return static_cast<std::uint16_t>(
            kbm::play_buttons(held & ~kbm::bit(Action::Jump), false)
            | kbm::press_if(kbm::holds(held, Action::MoveForward), kbm::kCross)
            | kbm::press_if(kbm::holds(held, Action::MoveBack), kbm::kSquare)
            | kbm::press_if(jump, kbm::kL1)
        );
    }

    return static_cast<std::uint16_t>(
        kbm::play_buttons(held, false) | kbm::press_if(crouch && c == "hovership", kbm::kSquare)
    );
}

// The button that Fire presses in `touch` (with its hint `hint`), where the Circle of a gun does
// nothing: Clank and Qwark without a gun strike (Square), and the Hacker's puzzle shoots by Cross.
// 0 where Fire stays Circle.
inline std::uint16_t fire_button(const char* touch, const char* hint) {
    const std::string_view c = touch != nullptr ? touch : "";
    const bool gun = hint != nullptr && std::string_view(hint) == "blaster";

    // No gun to fire.
    if (c == "clank" || (c == "vidcomic" && !gun)) {
        return kbm::kSquare;
    }

    return c == "hacker" ? kbm::kCross : std::uint16_t{0};
}

}  // namespace kbm3
