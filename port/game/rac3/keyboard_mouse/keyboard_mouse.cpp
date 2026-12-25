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
// (hero_item_request), in multiplayer through the game's equip by id (mp_weapons.hpp). The button
// icons show the player's keys (key_icons.hpp). It writes the pad report, in play those cameras'
// views, and the fonts' icons (pictures only), never other game state. In menus the mouse points at
// the rows and the button icons the game drew (menus.hpp), and presses the pad for them.

#include "keyboard_mouse.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "game/common/keyboard_mouse/core.hpp"
#include "game/common/keyboard_mouse/direct.hpp"
#include "game/rac3-pal/host/menu_grids.h"
#include "game/rac3-pal/host/menu_texts.h"
#include "game/rac3-pal/host/mouse_cameras.h"
#include "grids.hpp"
#include "key_icons.hpp"
#include "menus.hpp"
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
// The right stick only counts as moved this tick (cameras()).
bool g_stick_mark = false;
kbm::WeaponKeys g_weapons;
// The button icons painted as the player's keys.
kbm3::KeyIcons g_icons;
// What the menus drew last, and the ticks since they did.
kbm3::MenuFrame g_menu;
int g_menu_age = 0;
// The row of a list the selection is on its way to.
kbm3::ListSeek g_seek;
// The menus of pictures up now, how many, and the item the selection is on its way to.
std::array<kbm3::Grid, OPENRAC_RAC3_GRIDS_MAX> g_grids{};
int g_grid_count = 0;
kbm3::GridSeek g_grid_seek;
// The pointer's last place in a menu, in the game's pixels.
float g_last_px = -1.0f;
float g_last_py = -1.0f;
// Whether the button of a click the mouse took is still down, whether it holds a slider, and the
// way the slider goes (0 when it is there).
bool g_click_held = false;
bool g_sliding = false;
std::uint16_t g_slide = 0;
// The free-look camera's tilt limit, from the game's pitch limits at its last turn.
float g_fps_limit = kbm::kFirstPersonTiltLimit;
// The mouse's way on the respawn map since its last step, and the ticks until the next.
float g_map_x = 0.0f;
float g_map_y = 0.0f;
int g_map_wait = 0;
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
// The right stick that counts as moved: the most any of the game's checks asks for is 0.3 (the
// gravity camera, func_L11_003C7B60).
constexpr float kStickMark = 0.35f;

// A tick's input and where the game is, with the on-screen pad's context.
struct Tick : kbm::TickInput {
    const char* touch = nullptr;  // The on-screen pad's context name, null for none.
    const char* hint = nullptr;   // Its first hint, null for none.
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
            g_weapons,
            g_set.binds,
            t,
            openrac_rac3_mp_held(),
            openrac_rac3_mp_last_weapon(),
            g_play.tick,
            [](std::int32_t id) { return openrac_rac3_mp_equip(id) != 0; }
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

// ---- The menus ----

// The ticks the menus' last picture stands while no frame draws any.
constexpr int kMenuKeptTicks = 3;
// How near the pointer a slider's knob stops, and how far from its track a click takes it.
constexpr float kSliderReach = 4.0f;
constexpr float kSliderGrip = 8.0f;

// Takes what the menus drew since the last tick.
void take_menu() {
    std::array<openrac_rac3_menu_text, OPENRAC_RAC3_MENU_TEXTS_MAX> texts{};
    std::array<openrac_rac3_menu_icon, OPENRAC_RAC3_MENU_ICONS_MAX> icons{};
    std::array<openrac_rac3_menu_box, OPENRAC_RAC3_MENU_BOXES_MAX> boxes{};
    const auto n_texts = static_cast<std::size_t>(openrac_rac3_take_menu_texts(texts.data()));
    const auto n_icons = static_cast<std::size_t>(openrac_rac3_take_menu_icons(icons.data()));
    const auto n_boxes = static_cast<std::size_t>(openrac_rac3_take_menu_boxes(boxes.data()));

    // No frame drew any: the last ones stand a little longer.
    if (n_texts + n_boxes == 0 && ++g_menu_age <= kMenuKeptTicks) {
        return;
    }

    g_menu_age = 0;
    g_menu.texts.clear();
    g_menu.icons.clear();
    g_menu.boxes.clear();

    // Each text.
    for (std::size_t i = 0; i < n_texts; ++i) {
        const openrac_rac3_menu_text& t = texts[i];

        g_menu.texts.push_back({{t.x0, t.y0, t.x1, t.y1}, t.has_icon != 0});
    }

    // Each button icon.
    for (std::size_t i = 0; i < n_icons; ++i) {
        const openrac_rac3_menu_icon& t = icons[i];

        g_menu.icons.push_back({kbm3::button_of_code(t.code), {t.x0, t.y0, t.x1, t.y1}});
    }

    // Each box.
    for (std::size_t i = 0; i < n_boxes; ++i) {
        g_menu.boxes.push_back({boxes[i].x0, boxes[i].y0, boxes[i].x1, boxes[i].y1});
    }
}

// Forgets what the mouse was doing in a menu.
void drop_menu_mouse() {
    g_seek.stop();
    g_grid_seek.stop();
    g_grid_count = 0;
    g_sliding = false;
    g_slide = 0;
}

// The slider the mouse holds, with the pointer at `px`: left or right held into `v` until the knob
// is under the pointer. A slider moves in steps, so it stops where it would turn back.
void slide(const kbm3::RowHit& row, float px, kbm::Virtual& v) {
    const kbm3::Slider s = row.list ? kbm3::slider_on(g_menu, row.bar) : kbm3::Slider{};

    // The slider is gone.
    if (!s.there) {
        g_sliding = false;
        return;
    }

    const float goal = kbm::clamp(px, s.track.x0, s.track.x1);
    const std::uint16_t way = goal < s.knob ? kbm::kLeft : kbm::kRight;

    // The first press of a hold picks the way; the pointer moved on picks again.
    if (g_slide == 0 && std::abs(goal - s.knob) > kSliderReach) {
        g_slide = way;
    } else if (g_slide != way) {
        g_slide = 0;
    }

    v.held = static_cast<std::uint16_t>(v.held | g_slide);
}

// A `click` or a move of the pointer onto (`px`, `py`) of a list's `row`. Returns whether it took
// the click.
bool list_mouse(const kbm3::RowHit& row, bool click, bool moved, float px, float py) {
    // On no row.
    if (!row.hit) {
        return false;
    }

    // Already there: a click confirms, or takes the slider's knob.
    if (row.selected) {
        // The way ends here; a click's is about to confirm by itself.
        if (!click) {
            return false;
        }

        const kbm3::Slider s = kbm3::slider_on(g_menu, row.bar);

        g_seek.stop();

        // A slider follows the mouse while the button is down.
        if (s.there && s.track.contains(px, py, kSliderGrip)) {
            g_sliding = true;
            g_slide = 0;
        } else {
            g_play.pulses.push(kbm::kCross);
        }

        return true;
    }

    // Another row: a click goes there and confirms, a move only goes there.
    if (click && g_seek.to(row.y)) {
        g_seek.confirm();
    } else if (click || (moved && !g_seek.to(row.y))) {
        g_seek.start(row.y, click);
    }

    return click;
}

// A `click` or a move of the pointer onto (`px`, `py`) of the menus of pictures up now. Returns
// whether it took the click: always, as the space beside their items does nothing.
bool grid_mouse(bool click, bool moved, float px, float py) {
    // Each grid; the pointer is on one of them at most.
    for (int i = 0; i < g_grid_count; ++i) {
        const kbm3::Grid& g = g_grids[static_cast<std::size_t>(i)];
        const int cell = kbm3::cell_at(g, px, py);

        // On none of its items.
        if (cell < 0) {
            continue;
        }

        const bool way = g_grid_seek.to(g.kind, cell);

        // Already there: a click confirms.
        if (click && cell == g.selected && !way) {
            g_grid_seek.stop();

            // Only where Cross does something.
            if (kbm3::selected_confirms(g)) {
                g_play.pulses.push(kbm::kCross);
            }
        } else if (click && way && kbm3::click_confirms(g)) {
            g_grid_seek.confirm();
        } else if (!way && (click || (moved && kbm3::hover_selects(g)))) {
            g_grid_seek.start(g.kind, cell, click && kbm3::click_confirms(g));
        }
    }

    return click;
}

// The wheel on a vendor's strip steps through its items. Returns whether a strip is up.
bool strip_wheel(const Tick& t) {
    // No strip up.
    if (g_grid_count == 0 || g_grids[0].kind != OPENRAC_RAC3_GRID_STRIP) {
        return false;
    }

    // Up goes back, down goes on.
    if (kbm::wheel_notch(g_set.binds, t, Action::MenuUp)) {
        g_play.pulses.push(kbm::kLeft);
    } else if (kbm::wheel_notch(g_set.binds, t, Action::MenuDown)) {
        g_play.pulses.push(kbm::kRight);
    }

    return true;
}

// Out of `play` the mouse points at the menus' items: the row under it becomes the selected one, a
// click confirms it, and a click on a button's icon presses that button. A click it takes is not
// the game's Cross while its button stays down, so Cross is taken out of the actions `held`.
void menus_mouse(const Tick& t, bool play, kbm::ActionSet& held, kbm::Virtual& v) {
    float width = kbm::kScreenWidth;
    float height = kbm::kScreenHeight;

    take_menu();

    // In play, on menus that take the mouse themselves, or turned off.
    if (play || openrac_rac3_menu_screen(&width, &height) == 0 || !g_set.menu_mouse) {
        drop_menu_mouse();
        g_click_held = false;
        return;
    }

    const bool click = t.pointer && kbm::mouse_bind(g_set.binds, t, Action::MenuConfirm, true);
    const bool down = kbm::mouse_bind(g_set.binds, t, Action::MenuConfirm, false);
    const bool popup = kbm3::popup_up(g_menu);

    g_grid_count = popup ? 0 : openrac_rac3_menu_grids(g_grids.data());

    // A page of pictures has no list.
    const kbm3::Box* bar = popup || g_grid_count > 0 ? nullptr : kbm3::selected_bar(g_menu);
    const std::uint16_t step = g_seek.update(bar, g_play.pulses.idle());

    // A step toward the row clicked or pointed at, or its Cross; a slider clicked there is held.
    if (step == kbm::kCross && kbm3::slider_on(g_menu, *bar).there) {
        g_sliding = true;
        g_slide = 0;
    } else if (step != 0) {
        g_play.pulses.push(step);
    }

    const std::uint16_t grid_step =
        g_grid_seek.update(g_grids.data(), g_grid_count, g_play.pulses.idle());

    // A step toward the picture clicked or pointed at, or its Cross.
    if (grid_step != 0) {
        g_play.pulses.push(grid_step);
    }

    // The pointer is off the picture.
    if (!t.pointer) {
        g_sliding = false;
        return;
    }

    const float px = t.in->pointer_x * width;
    const float py = t.in->pointer_y * height;
    const bool moved = std::abs(px - g_last_px) >= 0.5f || std::abs(py - g_last_py) >= 0.5f;
    const kbm3::RowHit row = bar == nullptr ? kbm3::RowHit{} : kbm3::row_at(g_menu, px, py);

    g_last_px = px;
    g_last_py = py;
    g_sliding = g_sliding && down;

    const std::uint16_t icon = click ? kbm3::icon_at(g_menu, px, py) : std::uint16_t{0};
    const bool dialog = popup || t.where == Context::Dialog;

    // A click on a button's icon or its words presses it; else the list has it.
    if (icon != 0) {
        g_seek.stop();
        g_grid_seek.stop();
        g_play.pulses.push(icon);
        g_click_held = true;
    } else if (g_sliding) {
        slide(row, px, v);
    } else if (g_grid_count > 0) {
        g_click_held = grid_mouse(click, moved, px, py) || g_click_held;
    } else if (list_mouse(row, click, moved, px, py)
               || (click && !kbm3::click_is_cross(g_menu, row.list, dialog))) {
        g_click_held = true;
    }

    // The click's button is still down: its confirm presses nothing.
    g_click_held = g_click_held && down;

    if (g_click_held) {
        held &= ~kbm::bit(Action::MenuConfirm);
    }
}

// A key that moves or leaves the menu, in the actions `held`, ends the mouse's way to a row: its
// Cross must not land on another item or page.
void keys_end_seek(kbm::ActionSet held) {
    // Each action that moves or leaves.
    for (const Action a :
         {Action::MenuBack,
          Action::Pause,
          Action::MenuUp,
          Action::MenuDown,
          Action::MenuLeft,
          Action::MenuRight}) {
        // Held now: the player took over.
        if ((held & kbm::bit(a)) != 0) {
            g_seek.stop();
            g_grid_seek.stop();
        }
    }
}

// ---- A match's own keys ----

// How far the mouse goes, in pixels, for one step on the respawn map, and the ticks between steps.
constexpr float kMapStep = 60.0f;
constexpr int kMapStepTicks = 8;

// What a match reads apart from single player, out of the actions `held` into `v` in `play`: the
// Camera reset key shows your health (L3), and on the map a dead player picks where to come back on,
// the movement keys and the mouse are the d-pad and a click is Cross.
void match_keys(const Tick& t, bool play, kbm::ActionSet held, kbm::Virtual& v) {
    // Only in a match's play.
    if (!play || openrac_rac3_kbm_multiplayer() == 0) {
        g_map_x = g_map_y = 0.0f;
        return;
    }

    v.held |= kbm::press_if(kbm::holds(held, Action::CameraReset), kbm::kL3);

    // Alive: the rest is play's.
    if (openrac_rac3_mp_dead() == 0) {
        g_map_x = g_map_y = 0.0f;
        return;
    }

    v.held |= kbm::press_if(kbm::pressed_now(g_set.binds, t, Action::Fire), kbm::kCross);
    v.held |= kbm::press_if(kbm::holds(held, Action::MoveForward), kbm::kUp);
    v.held |= kbm::press_if(kbm::holds(held, Action::MoveBack), kbm::kDown);
    v.held |= kbm::press_if(kbm::holds(held, Action::MoveLeft), kbm::kLeft);
    v.held |= kbm::press_if(kbm::holds(held, Action::MoveRight), kbm::kRight);

    // The last step is let go before the next.
    if (g_map_wait > 0) {
        --g_map_wait;
        return;
    }

    // The mouse counts with the cursor captured.
    if (t.play) {
        g_map_x += t.in->mouse_dx;
        g_map_y += t.in->mouse_dy;
    }

    const bool across = std::abs(g_map_x) >= std::abs(g_map_y);

    // Gone far enough: one step the way it went most.
    if (std::abs(across ? g_map_x : g_map_y) >= kMapStep) {
        v.held |= across ? (g_map_x > 0.0f ? kbm::kRight : kbm::kLeft)
                         : (g_map_y > 0.0f ? kbm::kDown : kbm::kUp);
        g_map_x = g_map_y = 0.0f;
        g_map_wait = kMapStepTicks;
    }
}

// ---- The cameras ----

// The mouse and the gyro on the cameras, with the `ring` closed and the pad's right stick not
// turning them (`pad_look`): in play with the cursor captured the mouse turns the follow and
// free-look cameras, a turret and a match's vehicles itself, and is the right stick into `v` for
// any other camera; the pad's own stick (`pad_buttons` held for the gyro's aim) wins. The Mirrored
// Levels cheat turns the motion across round.
void cameras(const Tick& t, bool ring, bool pad_look, std::uint16_t pad_buttons, kbm::Virtual& v) {
    const bool match = openrac_rac3_kbm_multiplayer() != 0;
    // Vehicles turn by the stick, up and down too.
    const bool vehicle = t.touch != nullptr && kbm3::in_vehicle(t.touch);
    // A scope slows the mouse as it slows the game's own stick.
    const float zoom = match ? openrac_rac3_mp_zoom() : 1.0f;

    kbm::DirectCameras::Motion m = g_cams.motion(
        t, g_set, ring, pad_look, v.held | pad_buttons, zoom, mirrored(), g_play.tick
    );

    // From a tilt held to a speed, or back: the stick starts again at rest.
    if (vehicle != g_cams.stick_speed) {
        g_play.look.reset();
    }

    g_cams.stick_speed = vehicle;

    float stick_x = 0.0f;
    float stick_y = 0.0f;
    bool steers = false;

    // In a vehicle or a turret whose angles the mouse turns, no camera or stick gets the motion.
    // Single player's Hovership steers by a stick of its own.
    if (vehicle) {
        const float dx = m.looks ? m.dx : 0.0f;
        const float dy = m.looks ? m.dy : 0.0f;
        const float yaw = kbm::DirectLook::yaw(dx, dy, g_set.look);
        const float down = kbm::DirectLook::pitch(dx, dy, g_set.look);

        const bool ship = !match && std::string_view(t.touch) == "hovership";

        // The pad's own stick wins over the ship's, and the mouse goes on from where that ends.
        if (ship && t.play && !pad_look && !ring) {
            steers = openrac_rac3_ship_stick(yaw, down, &stick_x, &stick_y) != 0;
        } else if (ship) {
            openrac_rac3_vehicle_left();
        }

        m.looks = m.looks && !steers && openrac_rac3_vehicle_mouse(t.touch, yaw, down) == 0;
    } else {
        openrac_rac3_vehicle_left();
    }

    g_cams.apply(t, m, pad_look, g_play.tick, g_play.look, g_set, v);

    // Single player's levels steer the camera in some places until the stick moves (camera volumes,
    // gravity). While the mouse turns the follow camera the stick counts as moved, and the camera's
    // own turn by it is taken back (follow_mouse).
    g_stick_mark = !match && g_cams.follows && (m.dx != 0.0f || m.dy != 0.0f) && v.right_x == 0.0f;

    // The mark, the way the mouse goes.
    if (g_stick_mark) {
        v.right_x = m.dx < 0.0f ? -kStickMark : kStickMark;
    }

    // The ship's stick is held also after the mouse rests, until the ship is there.
    if (steers) {
        v.right_x = stick_x;
        v.right_y = stick_y;
    }
}

// The follow camera, before it turns by the stick (mouse_cameras.h): the arm it wants and the arm
// it eases towards turned and tilted alike by the mouse's motion (kbm::turn_orbit) about the
// camera's axis (`up`), so the view turns at once; the tilt held through the game's own target
// (the stick state and the value it tilts by, `tilt`). The camera's locks stop the mouse as they
// stop the stick.
void follow_mouse(std::uint32_t camera, std::uint32_t turn, std::uint32_t tilt, const float up[3]) {
    const kbm::DirectCameras::Taken f = g_cams.take_follow(g_play.tick);
    const openrac::Memory m = g_mod->memory();

    // The stick only counts as moved: the mouse turns the camera itself.
    if (g_stick_mark && turn != 0) {
        m.write<float>(turn, 0.0f);
    }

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

// Whether the player aims with the mouse now: no aim help meant for a stick may move the view.
bool aims_with_mouse() {
    return g_cams.mouse_counts && !g_cams.pad_look && openrac::frontend::keyboard_mouse_in_use();
}

// The turn the next tick makes for mouse motion it has not read yet (frontend/mouse_turn.h): the
// free-look camera turns about the world's up within the game's pitch limits, the follow camera
// within its tilt range (kbm::DirectCameras::frame_turn).
bool picture_turn(float dx, float dy, openrac::frontend::MouseTurn* out) {
    // No mod yet: the frames are the interpolated camera.
    if (g_mod == nullptr) {
        return false;
    }

    // As the tick will read it, slowed by a scope.
    const float zoom = openrac_rac3_kbm_multiplayer() != 0 ? openrac_rac3_mp_zoom() : 1.0f;

    return g_cams.frame_turn(
        dx * zoom,
        dy * zoom,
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
    std::array<Action, 8> actions = kbm::prompt_actions(t.where, -1);

    // Lock-strafe and first person: the shoulder buttons do other jobs (places.hpp).
    if (kbm3::strafes(t.touch)) {
        actions[kp::L1] = Action::Jump;
        actions[kp::L2] = Action::FirstPerson;
        actions[kp::R1] = Action::Fire;
        actions[kp::R2] = Action::Crouch;
    }

    // Vehicles have jobs of their own for the buttons (places.hpp).
    if (kbm3::in_vehicle(t.touch)) {
        const std::string_view vehicle = t.touch;

        actions[kp::R1] = Action::Fire;

        // The Turboslider's pedals and its slide; the Hovership's way down.
        if (vehicle == "turboslider") {
            actions[kp::kCross] = Action::MoveForward;
            actions[kp::kSquare] = Action::MoveBack;
            actions[kp::L1] = Action::Jump;
        } else if (vehicle == "hovership") {
            actions[kp::kSquare] = Action::Crouch;
        }
    }

    kp::Labels labels = kbm::prompt_labels(g_set, actions);

    // On the keyboard, in a text entry out of play.
    if (t.typing && t.where != Context::Play && !labels[kp::kCross].empty()) {
        labels = typing_labels();
    }

    openrac_rac3_menu_tab_icons(labels[kp::L2].empty() ? 0 : 1);
    g_icons.update(g_mod->memory(), openrac_rac3_kbm_fonts(), labels);
}

// The tick's pad from the keyboard and mouse, over the gamepad's `pad`.
void step(const openrac_input* in, kbm::PadState pad) {
    const Tick t = tick_of(in);
    bool changed = false;
    kbm::ActionSet held = g_play.begin(*g_mod, g_set, t, changed);
    const bool play = t.where == Context::Play;
    kbm::Virtual v;

    // Another place has other items.
    if (changed) {
        drop_menu_mouse();
    }

    keys_end_seek(held);
    menus_mouse(t, play, held, v);

    v.held = static_cast<std::uint16_t>(
        v.held
        | (kbm3::strafes(t.touch)      ? kbm3::foot_strafe_buttons(held)
           : kbm3::in_vehicle(t.touch) ? kbm3::vehicle_buttons(t.touch, held)
                                       : kbm::buttons_with_dialog(t.where, held))
    );

    // Fire also presses what strikes or shoots here without a gun (places.hpp).
    if (kbm::holds(held, Action::Fire)) {
        v.held = static_cast<std::uint16_t>(v.held | kbm3::fire_button(t.touch, t.hint));
    }

    g_play.menu_steps(g_set.binds, t, held, !strip_wheel(t), play, v);
    const bool ring = g_play.quick_select(t, held, g_set, v);

    weapons(t);
    match_keys(t, play, held, v);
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
    // Both discs run at 60 ticks a second in the port (rac3_pal60.py).
    g_set = kbm::read_settings(mod, 60.0f);
}

// Resets the keyboard and mouse's state, as at a new load.
void reset_state() {
    g_play.reset();
    g_cams.reset();
    g_weapons = {};
    g_menu = {};
    g_click_held = false;
    drop_menu_mouse();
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
    openrac_rac3_set_fps_mouse([](std::uint32_t fps, int orbit) {
        fps_mouse(fps, orbit != 0);
        return static_cast<int>(aims_with_mouse());
    });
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
