// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Keyboard and mouse for Up Your Arsenal, built into the port (keyboard_mouse.h). What every game
// does alike (the settings, binds, sticks, cursor and pad report) is game/common/keyboard_mouse's
// (core.hpp, kbm.hpp, the shared manifest); this file adds Up Your Arsenal's own: where the game is,
// from the on-screen pad's context (touch.c, places.hpp), and its follow and free-look cameras
// (first person and lock-strafe), which the mouse turns itself (mouse_cameras.h). Out of them the
// mouse is the right stick; in multiplayer the mouse turns the match's camera the same way. The
// number keys and the wheel take a Quick Select slot's item through the game's own request
// (hero_item_request), in multiplayer through the game's equip by id (mp_weapons.hpp). The button icons show the player's keys
// (key_icons.hpp). It writes the pad report, in play those cameras' views, and the fonts' icons
// (pictures only), never other game state.

#include "keyboard_mouse.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "game/common/keyboard_mouse/core.hpp"
#include "game/common/keyboard_mouse/direct.hpp"
#include "game/rac3-pal/host/mouse_cameras.h"
#include "key_icons.hpp"
#include "mp_weapons.hpp"
#include "openrac/game_host.h"
#include "openrac/mod.hpp"
#include "places.hpp"

namespace {

namespace kp = openrac::key_prompts;

using kbm::Action;
using kbm::Context;

// The versions the port builds of the game: PAL and NTSC-U. Their addresses come from the host C
// (mouse_cameras.h), which each version's build carries in its own place.
constexpr std::array<std::string_view, 2> kVersions = {"pal", "ntsc"};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the mod's free functions and the game's hooks carry no state pointer (11.4)
// The mod's handle and the running disc's places, set at load.
openrac::Mod* g_mod = nullptr;
openrac_rac3_kbm_places g_places{};

// The settings, read at load and again when they change.
kbm::Settings g_set;

// What the keys and the mouse hold now, the cameras the mouse turns and the weapon keys.
kbm::PlayState g_play;
kbm::DirectCameras g_cams;
kbm::WeaponKeys g_weapons;
// The button icons painted as the player's keys.
kbm3::KeyIcons g_icons;
// The free-look camera's tilt limit, from the game's pitch limits at its last turn.
float g_fps_limit = kbm::kFirstPersonTiltLimit;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// The follow camera's data (its +0x70): the arm it wants from the point it orbits and the arm it
// eases towards that, then the stick state: the tilt target and its spring's speed, and the flags
// that lock the stick's x (bit 0) and y (bit 1) (seen in game code: func_L01_003E9500,
// func_L01_003EA190, func_L01_003E8F90).
constexpr std::uint32_t kFollowArm = 0x180u;
constexpr std::uint32_t kFollowEasedArm = 0x190u;
constexpr std::uint32_t kFollowTiltTarget = 0x1E8u;
constexpr std::uint32_t kFollowTiltSpeed = 0x1ECu;
constexpr std::uint32_t kFollowFlags = 0x1F0u;
// The free-look camera's state (FpsCamVars, seen in game code: func_L01_00413138): its yaw and
// pitch (radians, > 0 looks down), the pitch's limits, its flags, the frame it is held in and the
// look it keeps in that frame's place.
constexpr std::uint32_t kFpsYaw = 0x40u;
constexpr std::uint32_t kFpsPitch = 0x60u;
constexpr std::uint32_t kFpsPitchMax = 0xB4u;
constexpr std::uint32_t kFpsPitchMin = 0xB8u;
constexpr std::uint32_t kFpsFlags = 0xE0u;
constexpr std::uint32_t kFpsFrame = 0xE8u;
constexpr std::uint32_t kFpsLook = 0xF0u;
// The flag that makes the camera ignore its frame (seen in game code: func_L01_00413138).
constexpr std::uint16_t kFpsFrameIgnored = 2;
// The size of the free-look camera's state the hook reads.
constexpr std::uint32_t kFpsBytes = 0x100u;
// The size of the follow camera's data the hook reads.
constexpr std::uint32_t kFollowBytes = 0x200u;
// The hero's block: the item in his hand (seen in game code: func_00393C40).
constexpr std::uint32_t kHeroHeld = 0x1228u;
// One whole turn, in radians.
constexpr float kTurn = 6.2831855f;

// A tick's input and where the game is, with the on-screen pad's context.
struct Tick : kbm::TickInput {
    const char* touch = nullptr;  // The on-screen pad's context name, null for none.
};

// Whether the Mirrored Levels cheat is on: the game then draws the world mirrored, but its camera
// stick reads never check it (seen in game code: func_003861F0 flips the view's side row;
// func_L01_003E92F8 and func_L01_00413138 turn as without it), so the mouse turns round with it.
// The multiplayer maps have no such cheat, and the byte is the single-player program's.
bool mirrored() {
    return openrac_rac3_kbm_multiplayer() == 0
           && g_mod->memory().read<std::uint8_t>(g_places.mirror) != 0;
}

// ---- Weapons ----

// The number keys, the wheel and Last weapon: the Quick Select item they name, asked for as the
// game's own request does (hero_item_request); in multiplayer the ring's weapon, through the
// game's equip by id (mp_weapons.hpp). Only on foot, and not while the Quick Select is open (it
// picks the slot itself).
void weapons(const Tick& t) {
    // The Quick Select open, or not on foot: the keys take nothing.
    if (g_play.ring_open || !kbm3::on_foot(t.touch)) {
        return;
    }

    // Multiplayer: the match's own weapons, by the game's equip.
    if (openrac_rac3_kbm_multiplayer() != 0) {
        kbm3::mp_weapon_keys(
            g_weapons, g_set.binds, t, openrac_rac3_mp_held(), g_play.tick, [](std::int32_t id) {
                return openrac_rac3_mp_equip(id) != 0;
            }
        );
        return;
    }

    const openrac::Memory m = g_mod->memory();
    const std::int32_t item = g_weapons.pick(
        g_set.binds,
        t,
        kbm::slots_at(m, g_places.quick_select),
        m.read<std::int32_t>(g_places.hero + kHeroHeld),
        g_play.tick
    );

    // An item to take that the game took up.
    if (item != 0 && openrac_rac3_equip(item) != 0) {
        g_weapons.asked_for(item, g_play.tick);
    }
}

// ---- Where the game is, and the keys ----

// Returns the tick's input `in` with where the game is (kbm::touch_tick).
Tick tick_of(const openrac_input* in) {
    return kbm::touch_tick<Tick>(in, kbm3::context_of);
}

// ---- The cameras ----

// The mouse and the gyro on the cameras, with the `ring` closed and the pad's right stick not
// turning them (`pad_look`): in play with the cursor captured the mouse turns the follow and
// free-look cameras itself, and is the right stick into `v` for any other camera; the pad's own
// stick (`pad_buttons` held for the gyro's aim) wins. The Mirrored Levels cheat turns the motion
// across round.
void cameras(const Tick& t, bool ring, bool pad_look, std::uint16_t pad_buttons, kbm::Virtual& v) {
    const kbm::DirectCameras::Motion m = g_cams.motion(
        t, g_set, ring, pad_look, v.held | pad_buttons, 1.0f, mirrored(), g_play.tick
    );

    g_cams.apply(t, m, pad_look, g_play.tick, g_play.look, g_set, v);
}

// The follow camera, before it turns by the stick (mouse_cameras.h): the arm it wants and the arm
// it eases towards turned and tilted alike by the mouse's motion (kbm::turn_orbit) about the
// camera's axis (`up`), so the view turns at once; the tilt held through the game's own target
// (the stick state and the value it tilts by, `tilt`). The camera's locks stop the mouse as they
// stop the stick.
void follow_mouse(std::uint32_t camera, std::uint32_t turn, std::uint32_t tilt, const float up[3]) {
    (void)turn;
    const kbm::DirectCameras::Taken f = g_cams.take_follow(g_play.tick);
    const openrac::Memory m = g_mod->memory();
    const std::uint32_t data = kbm::moby_vars(m, camera);

    // Camera data outside RAM, or no stick value: no turn, and no tilt held. The stick values sit
    // on the game's stack, the port's own region and not RAM, where the game's read puts them.
    if (!kbm::in_ram(data, kFollowBytes) || tilt == 0) {
        g_cams.tilt.held = false;
        return;
    }

    const auto flags = m.read<std::uint32_t>(data + kFollowFlags);

    g_cams.follow_up = kbm::unit_or({up[0], up[1], up[2]}, kbm::kWorldUp);
    g_cams.follow_locks.turn = (flags & 1u) != 0;
    g_cams.follow_locks.tilt = (flags & 2u) != 0;

    // The mouse does not turn the camera now: it holds no tilt.
    if (!f.turns) {
        g_cams.tilt.held = false;
        return;
    }

    std::array<kbm::Vec3, 2> arms =
        {kbm::read_vec(m, data + kFollowArm), kbm::read_vec(m, data + kFollowEasedArm)};
    const bool moved = g_cams.turn_follow(arms, kbm::kFollowTiltRange, f.dx, f.dy, g_set.look);

    kbm::write_arms(m, data + kFollowArm, data + kFollowEasedArm, arms, moved);
    kbm::hold_tilt(
        m,
        g_cams.tilt,
        kbm::kFollowTiltRange,
        data + kFollowTiltTarget,
        data + kFollowTiltSpeed,
        tilt
    );
}

// Returns `a` brought into -pi..pi.
float wrapped(float a) {
    return std::remainder(a, kTurn);
}

// Turns the free-look camera's look (`look`, a unit vector) by `yaw` about the world's up and down
// by `down`; the game takes its angles from it while it is held in a frame.
kbm::Vec3 turned_look(kbm::Vec3 look, float yaw, float down) {
    look = kbm::rotate(kbm::unit_or(look, {1.0f, 0.0f, 0.0f}), kbm::kWorldUp, yaw);
    const kbm::Vec3 side = kbm::unit_or(kbm::cross(look, kbm::kWorldUp), {0.0f, -1.0f, 0.0f});

    // A turn about the view's side looks up, so looking down turns the other way.
    return kbm::rotate(look, side, -down);
}

// The free-look camera, before it turns by the stick (mouse_cameras.h): its yaw and pitch turned
// by the mouse's motion, the pitch within the game's limits, so the game builds the view from them
// this tick. Held in a frame (a moving platform's), the game takes its angles from the look it
// kept, so the look is turned instead. The multiplayer third-person camera (`orbit`) turns the
// same way but counts as a follow camera (not aiming, for the gyro).
void fps_mouse(std::uint32_t fps, bool orbit) {
    const kbm::DirectCameras::Taken a =
        orbit ? g_cams.take_follow(g_play.tick) : g_cams.take_aim(g_play.tick);

    // The state outside RAM: the game's own view stands.
    if (!kbm::in_ram(fps, kFpsBytes)) {
        return;
    }

    const openrac::Memory m = g_mod->memory();
    const auto pitch_max = m.read<float>(fps + kFpsPitchMax);
    const auto pitch_min = m.read<float>(fps + kFpsPitchMin);

    // The game's limits, when they are numbers in order, are the frames' limits too.
    if (std::isfinite(pitch_max) && std::isfinite(pitch_min) && pitch_min < pitch_max) {
        g_fps_limit = std::fmin(std::fabs(pitch_max), std::fabs(pitch_min));
    }

    // Not aiming, or no motion: the game's view stands.
    if (!a.turns || (a.dx == 0.0f && a.dy == 0.0f)) {
        return;
    }

    const float yaw = kbm::DirectLook::yaw(a.dx, a.dy, g_set.look);
    const float down = kbm::DirectLook::pitch(a.dx, a.dy, g_set.look);
    const auto flags = m.read<std::uint16_t>(fps + kFpsFlags);
    const auto frame = m.read<std::uint32_t>(fps + kFpsFrame);

    g_cams.tick_yaw += yaw;

    // Held in a frame: the look the game takes its angles from is turned.
    if (frame != 0 && (flags & kFpsFrameIgnored) == 0) {
        const kbm::Vec3 look = turned_look(kbm::read_vec(m, fps + kFpsLook), yaw, down);

        // A look gone NaN or infinite is not written: the game's own view stands.
        if (kbm::finite(look)) {
            kbm::write_vec(m, fps + kFpsLook, look);
        }

        return;
    }

    const auto now_yaw = m.read<float>(fps + kFpsYaw);
    const auto now_pitch = m.read<float>(fps + kFpsPitch);

    // Angles that are no numbers are left to the game.
    if (!std::isfinite(now_yaw) || !std::isfinite(now_pitch)) {
        return;
    }

    m.write<float>(fps + kFpsYaw, wrapped(now_yaw + yaw));
    m.write<float>(fps + kFpsPitch, kbm::clamp(now_pitch + down, pitch_min, pitch_max));
}

// The turn the next tick makes for mouse motion it has not read yet (frontend/mouse_turn.h): the
// free-look camera turns about the world's up within the game's pitch limits, the follow camera
// within its tilt range (kbm::DirectCameras::frame_turn).
bool picture_turn(float dx, float dy, openrac::frontend::MouseTurn* out) {
    // No mod yet: the frames are the interpolated camera.
    if (g_mod == nullptr) {
        return false;
    }

    return g_cams.frame_turn(
        dx,
        dy,
        g_set,
        mirrored(),
        kbm::kWorldUp,
        {},
        g_fps_limit,
        kbm::follow_max_elevation(kbm::kFollowTiltRange),
        out
    );
}

// The keys that do what the on-screen keyboard names its buttons for, while the player types into
// it (mp_ui_keyboard.c): the buttons' own keys are letters there. A click presses the key under the
// cursor.
kp::Labels typing_labels() {
    kp::Labels labels{};

    labels[kp::kCross] = "MouseLeft";
    labels[kp::kSquare] = "Backspace";
    labels[kp::kTriangle] = "Escape";
    labels[kp::kCircle] = "Enter";
    labels[kp::L1] = "ShiftLeft";
    labels[kp::L2] = "CapsLock";
    labels[kp::R1] = "Space";

    return labels;
}

// The game's button icons show the player's keys while they are on the keyboard and mouse
// (key_icons.hpp), the game's own on the gamepad.
void paint_icons(const Tick& t) {
    kp::Labels labels = kbm::prompt_labels(g_set, kbm::prompt_actions(t.where, -1));

    // On the keyboard, in a text entry out of play.
    if (t.typing && t.where != Context::Play && !labels[kp::kCross].empty()) {
        labels = typing_labels();
    }

    g_icons.update(g_mod->memory(), openrac_rac3_kbm_fonts(), labels);
}

// The tick's pad from the keyboard and mouse, over the gamepad's `pad`.
void step(const openrac_input* in, kbm::PadState pad) {
    const Tick t = tick_of(in);
    const bool play = t.where == Context::Play;

    bool changed = false;
    const kbm::ActionSet held = g_play.begin(*g_mod, g_set, t, changed);
    kbm::Virtual v;

    v.held = kbm::buttons_with_dialog(t.where, held);
    g_play.menu_steps(g_set.binds, t, held, true, play, v);
    const bool ring = g_play.quick_select(t, held, g_set, v);

    weapons(t);
    cameras(t, ring, pad.look, pad.buttons, v);
    g_play.pad = v;
    paint_icons(t);
}

// Takes the host's pad read for `port`: fills the `size` bytes of `report` from this tick's keys
// and mouse.
void on_pad(int port, std::uint8_t* report, int size) {
    g_play.read_pad(*g_mod, port, report, size, step);
}

// Reads the settings into the mod's state, at load and when they change.
void read_settings(openrac::Mod& mod) {
    g_set = kbm::read_settings(mod, kbm::ticks_per_second(mod));
}

// Resets the keyboard and mouse's state, as at a new load.
void reset_state() {
    g_play.reset();
    g_cams.reset();
    g_weapons = {};
    g_fps_limit = kbm::kFirstPersonTiltLimit;
}

// Whether the running disc is one the port builds.
bool known_version(const openrac::Mod& mod) {
    // The running disc's version among the built ones.
    for (const std::string_view v : kVersions) {
        // This disc's version.
        if (mod.version() == v) {
            return true;
        }
    }

    return false;
}

// Loads the mod on Up Your Arsenal: reads the disc's places, resets the state and hooks the
// cameras and the pad. Throws on another game, an old port or an unknown disc.
void load(openrac::Mod& mod) {
    // This build is for Up Your Arsenal alone.
    if (mod.game() != "rac3") {
        throw openrac::Error("this is Up Your Arsenal's keyboard and mouse");
    }

    // The keyboard and mouse need the port's input interface.
    if (!mod.has_input()) {
        throw openrac::Error("needs OpenRAC with mod interface 1.3 (the keyboard and mouse)");
    }

    // An unknown disc has no places to read.
    if (!known_version(mod)) {
        throw openrac::Error("no addresses for the " + std::string(mod.version()) + " disc");
    }

    g_mod = &mod;
    openrac_rac3_kbm_places_of(&g_places);
    read_settings(mod);
    reset_state();
    mod.take_input(OPENRAC_INPUT_KEYBOARD | OPENRAC_INPUT_MOUSE);
    openrac_rac3_set_follow_mouse(
        [](std::uint32_t camera, std::uint32_t turn, std::uint32_t tilt, const float up[3]) {
            follow_mouse(camera, turn, tilt, up);
        }
    );
    openrac_rac3_set_fps_mouse([](std::uint32_t fps, int orbit) { fps_mouse(fps, orbit != 0); });
    openrac::frontend::set_mouse_turn(picture_turn);
    kbm::hook_ticks(mod, [] { read_settings(*g_mod); }, on_pad);
}

}  // namespace

namespace openrac::keyboard_mouse {

void query(openrac_mod_info* info) {
    kbm::query(info);
}

int load(const openrac_api* api, openrac_mod* mod) {
    return kbm::load(api, mod, ::load);
}

}  // namespace openrac::keyboard_mouse
