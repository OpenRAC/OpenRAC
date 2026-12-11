// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Keyboard and mouse for Going Commando, built into the port (keyboard_mouse.h). What every game
// does alike (the settings, binds, sticks, cursor and pad report) is game/common/keyboard_mouse's
// (core.hpp, kbm.hpp, the shared manifest); this file adds Going Commando's own: where the game is,
// from the on-screen pad's context (touch.c), its menus under the mouse (menus.hpp, places.hpp)
// and its follow and first-person cameras, which the mouse turns itself (follow_mouse.h). Out of
// them the mouse is the right stick. The number keys and the wheel take a Quick Select slot's item
// through the game's own Item_Equip. It writes the pad report, the fonts' button icons
// (key_prompts.h) and, in play, those cameras' views, never other game state.

#include "keyboard_mouse.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>

#include "game/common/keyboard_mouse/controls.hpp"
#include "game/common/keyboard_mouse/core.hpp"
#include "game/common/mods.h"
#include "game/rac2/host/follow_mouse.h"
#include "game/rac2/host/gui_texts.h"
#include "game/rac2/host/ui_quads.h"
#include "openrac/game_host.h"
#include "openrac/mod.hpp"
#include "places.hpp"

namespace {

using kbm::Action;
using kbm::Context;

// The game's fonts on each disc (key_prompts.h): the effect bank's word and the effect texture
// table. Then the hero's block (D_00189E20 on NTSC-U v1.01: g_heroPos - 0x80), the Quick Select's
// eight slots (g_equippedItemSlots: item ids, 0 for an empty one, slot 1 at the top then
// clockwise) and Item_Equip (rac2.item.equip), which puts an item in the hero's hand as the Quick
// Select does, by this disc's name for it.
struct Disc {
    const char* version;         // The host's version name.
    std::uint32_t font_bank;     // The effect bank's word.
    std::uint32_t font_table;    // The effect texture table.
    std::uint32_t hero;          // The hero's block.
    std::uint32_t quick_select;  // g_equippedItemSlots.
    const char* equip;           // Item_Equip's name on this disc.
};

// Each disc's row, by the host's version name: USA v1.01, PAL, USA v2.00.
constexpr std::array<Disc, 3> kDiscs = {{
    {"ntsc", 0x001B1604u, 0x001B9740u, 0x00189E20u, 0x001A73B8u, "func_002AD860"},
    {"pal", 0x001B1604u, 0x001B9740u, 0x00189EA0u, 0x001A7438u, "func_002AE3C0"},
    {"ntsc2", 0x001B1584u, 0x001B96C0u, 0x00189E20u, 0x001A73B8u, "func_002AE6C8"},
}};

// The console's main RAM, 32 MiB (documented).
constexpr std::uint32_t kRamBytes = 32u << 20;
// A tick number that stands for none yet.
constexpr std::uint32_t kNoTick = 0xFFFFFFFFu;

// The mod's handle and the running disc's row, set at load.
openrac::Mod* s_mod = nullptr;
const Disc* s_disc = nullptr;

// The settings, read at load and again when they change.
kbm::Settings s_set;
float s_last_px = -1.0f;  // the pointer's last place in a menu, game pixels
float s_last_py = -1.0f;  // The pointer's last place in a menu, down.

// What the keys and the mouse hold now.
kbm::Virtual s_pad;
kbm::KeyStick s_keys;
kbm::MouseLook s_look;
kbm::RingPointer s_ring;
kbm::Latch s_latch;
kbm::Pulser s_pulses;
kbm::MenuDirections s_dirs;
bool s_ring_open = false;                 // The Quick Select ring was open at the last tick.
std::uint32_t s_tick = kNoTick;           // The tick now, kNoTick before the first.
kbm::Capture s_capture;                   // Holds the cursor in the window while in play.
openrac::key_prompts::Painter s_painter;  // Draws the keys' icons over the fonts' button icons.

// The menus' texts the game drew last (gui_texts.h), kept while no frame drew any for a few ticks;
// a clicked text the selection is on its way to, and the ticks it may still take; whether the
// button of a click the mouse took is still down.
std::array<kbm::MenuText, OPENRAC_RAC2_GUI_TEXTS_MAX> s_texts{};
int s_text_count = 0;
int s_texts_age = 0;
constexpr int kTextsKeptTicks = 3;
bool s_click_pending = false;       // a clicked list item the selection is on its way to
std::uint16_t s_click_step = 0;     // The d-pad step each press makes.
int s_click_left = 0;               // steps still to press, then Cross
int s_click_wait = 0;               // Ticks to the next press.
bool s_click_confirm = true;        // Cross after the steps (not for a vendor's icon)
int s_hover_target = -1;            // the text the mouse last sent the selection to
constexpr int kClickStepTicks = 4;  // ticks between them, for the menu to follow
bool s_click_held = false;
kbm::GridSeek s_grid;       // a grid's selection frame on its way to a clicked cell
kbm::RingSeek s_ring_seek;  // the Quick Select ring's highlight on its way to a clicked slot
bool s_map_over = false;    // the pointer over the pause menu's map: the wheel zooms it, not steps
bool s_dragging = false;    // the button held since a press on a grid's cell, there
float s_drag_x = 0.0f;      // The drag's last place across.
float s_drag_y = 0.0f;      // The drag's last place down.
// The GUI sprites the last whole frame drew, and how many.
std::array<kbm::GuiSprite, kbm::kGridSpritesMax> s_sprites{};
int s_sprite_count = 0;
std::array<kbm::StripIcon, 16> s_strip{};  // a vendor's strip of item icons
int s_strip_count = 0;                     // How many of s_strip are in use.
// The button icons the last whole frame drew, and how many.
std::array<kbm::PromptSpot, OPENRAC_RAC2_PROMPT_SPOTS_MAX> s_spots{};
int s_spot_count = 0;

// The follow camera turned by the mouse itself (follow_mouse.h): the motion since its last turn,
// the tick it last turned at, and the tilt the mouse holds (the eye's elevation above Ratchet).
// While it runs the mouse is no right stick: no spring between the mouse and the view.
float s_follow_dx = 0.0f;
float s_follow_dy = 0.0f;
std::uint32_t s_follow_tick = kNoTick;
// A camera hook seen within this many ticks is still running.
constexpr std::uint32_t kFollowSeenTicks = 2;
bool s_follows = false;       // the mouse turns the follow camera itself now
bool s_gyro_on = false;       // the gyro aimed at the last tick: the frames between follow it too
bool s_mouse_counts = false;  // the mouse counted at the last tick (cursor captured in play)
bool s_pad_look = false;      // the pad's right stick has the camera
kbm::OrbitTilt s_tilt;        // The tilt the mouse holds.
kbm::OrbitLocks s_follow_locks;         // what the game locked at the camera's last turn
kbm::Vec3 s_follow_up = kbm::kWorldUp;  // Ratchet's up at the camera's last turn.
float s_follow_range = 0.0f;            // the game's tilt range, 0 for no tilt
// The mouse's turn the ticks since the last frame made (frontend/mouse_turn.h's tick_yaw).
float s_tick_yaw = 0.0f;
// The first-person camera (L1's view, the first-person mode) turned by the mouse itself
// (follow_mouse.h's aligned hook): the motion since its last turn, the tick it last ran at, the
// hero's up and the game's locks then. While it runs the mouse turns it, not the follow camera.
float s_aim_dx = 0.0f;
float s_aim_dy = 0.0f;
std::uint32_t s_aligned_tick = kNoTick;
bool s_aims = false;  // the mouse turns the first-person camera itself now
kbm::Vec3 s_aligned_up = kbm::kWorldUp;
kbm::OrbitLocks s_aligned_locks;
// The first-person view's tilt limit, radians from level (the game's, cam_aligned_update).
constexpr float kAlignedTiltLimit = 1.4660767f;
// The first-person camera's state: the view's tilt (radians, > 0 looks up).
constexpr std::uint32_t kAlignedTilt = 0x10u;
// The camera's data (its +0x70): the offset of the eye it wants from Ratchet, the offset it eases
// towards that, the stick state (the tilt target and its spring's speed) and the locks.
constexpr std::uint32_t kFollowWanted = 0x160u;
constexpr std::uint32_t kFollowEye = 0x170u;
constexpr std::uint32_t kFollowTiltTarget = 0x1C8u;
constexpr std::uint32_t kFollowTiltSpeed = 0x1CCu;
constexpr std::uint32_t kFollowLocks = 0x1D0u;

// A tick's input and where the game is, with the on-screen pad's context.
struct Tick : kbm::TickInput {
    const char* touch = nullptr;  // The on-screen pad's context name, null for none.
};

// Takes the menus' texts drawn since the last tick.
void take_texts() {
    std::array<openrac_rac2_gui_text, OPENRAC_RAC2_GUI_TEXTS_MAX> drawn{};
    const int n = openrac_rac2_take_gui_texts(drawn.data());

    // No frame drew any: the last ones stand a little longer.
    if (n == 0 && ++s_texts_age <= kTextsKeptTicks) {
        return;
    }

    s_texts_age = 0;
    s_text_count = n;

    // Each text as the menus' pointing reads it.
    for (int i = 0; i < n; ++i) {
        const openrac_rac2_gui_text& d = drawn[static_cast<std::size_t>(i)];
        kbm::MenuText& m = s_texts[static_cast<std::size_t>(i)];

        m = kbm::MenuText{d.element, d.colour, d.x0, d.y0, d.x1, d.y1, d.cell};
    }
}

// The button icons in the texts the last whole frame drew.
void take_spots() {
    std::array<openrac_rac2_prompt_spot, OPENRAC_RAC2_PROMPT_SPOTS_MAX> drawn{};
    const int n = openrac_rac2_take_prompt_spots(drawn.data());

    // Each icon as a rectangle in whole pixels, for the key prompts.
    for (int i = 0; i < n; ++i) {
        const openrac_rac2_prompt_spot& d = drawn[static_cast<std::size_t>(i)];

        const auto at = [](float v) {
            return static_cast<std::int32_t>(std::lround(v));
        };
        s_spots[static_cast<std::size_t>(i)] = kbm::PromptSpot{
            d.cell, kbm::Rect{at(d.x0), at(d.y0), at(d.x1 - d.x0), at(d.y1 - d.y0)}
        };
    }

    s_spot_count = n;
}

// The GUI sprite elements the last whole frame drew.
void take_sprites() {
    static std::array<openrac_rac2_ui_quad, OPENRAC_RAC2_UI_QUADS_MAX> drawn{};
    const int n = openrac_rac2_take_ui_quads(drawn.data());

    s_sprite_count = 0;
    s_strip_count = 0;

    // Sort the frame's quads into a vendor's strip icons and the grids' sprites.
    for (int i = 0; i < n; ++i) {
        const openrac_rac2_ui_quad& d = drawn[static_cast<std::size_t>(i)];
        // A textured 40-pixel quad low on the screen: an icon of a vendor's strip.
        const float w = d.x1 - d.x0;
        const float h = d.y1 - d.y0;

        // The size and place of a strip icon; the rest of the strip is cut at its array's size.
        if (d.element == 0 && d.tex0 != 0 && w > 30.0f && w < 50.0f && h > 30.0f && h < 50.0f
            && d.y0 >= 300.0f && s_strip_count < static_cast<int>(s_strip.size())) {
            s_strip[static_cast<std::size_t>(s_strip_count++)] =
                kbm::StripIcon{d.x0, d.y0, d.x1, d.y1};
        }

        // A quad with an element is a GUI sprite the grids and the ring follow.
        if (d.element != 0) {
            s_sprites[static_cast<std::size_t>(s_sprite_count++)] =
                kbm::GuiSprite{d.element, d.x0, d.y0, d.frame};
        }
    }
}

// The map (a level's, in the pause menu): where it was drawn lately, as fractions of the screen,
// and the mouse dragging it.
std::array<float, 4> s_map_box{};
int s_map_age = kTextsKeptTicks + 1;
bool s_map_drag = false;
float s_map_drag_x = 0.0f;
float s_map_drag_y = 0.0f;

// The mouse on the map: a press on it drags it (the map follows the mouse), the wheel over it
// zooms it, as the sticks do (Track/Zoom). Returns whether it took the click.
// Takes where the map was drawn since the last tick (every tick, so an old one never counts).
void take_map() {
    std::array<float, 4> box{};

    // A map drawn this tick replaces the box; else the old one ages out.
    if (openrac_rac2_take_map(box.data()) != 0) {
        s_map_box = box;
        s_map_age = 0;
    } else if (s_map_age <= kTextsKeptTicks) {
        ++s_map_age;
    }
}

// Takes the mouse on the map (see take_map's comment): true when it took the click.
bool map_mouse(const Tick& t, bool click) {
    const float x = t.in->pointer_x;
    const float y = t.in->pointer_y;

    s_map_over = s_map_age <= kTextsKeptTicks && x >= s_map_box[0] && x < s_map_box[2]
                 && y >= s_map_box[1] && y < s_map_box[3];

    // No map lately, or the button up: no drag; a click on the map starts one.
    if (s_map_age > kTextsKeptTicks
        || !kbm::mouse_bind(s_set.binds, t, Action::MenuConfirm, false)) {
        s_map_drag = false;
    } else if (click && s_map_over) {
        s_map_drag = true;
        s_map_drag_x = x;
        s_map_drag_y = y;
    }

    // The map follows the pointer while dragged, by the motion since the last tick.
    if (s_map_drag && (x != s_map_drag_x || y != s_map_drag_y)) {
        openrac_rac2_map_move(x - s_map_drag_x, y - s_map_drag_y, 0.0f);
        s_map_drag_x = x;
        s_map_drag_y = y;
    }

    // The wheel over the map zooms it, as the zoom stick does.
    if (s_map_over && t.in->wheel_y != 0.0f) {
        openrac_rac2_map_move(0.0f, 0.0f, t.in->wheel_y);
    }

    return click && s_map_over;
}

// How many of the texts shown are a list's (an element or a plain print, not an icon's line).
int list_texts() {
    int n = 0;

    // Count the shown texts that belong to a list; an icon's line has no element.
    for (int i = 0; i < s_text_count; ++i) {
        const kbm::MenuText& m = s_texts[static_cast<std::size_t>(i)];

        n += m.shown() && m.element != 0 ? 1 : 0;
    }

    return n;
}

// The navigation to the text at (px, py) of the game's screen.
kbm::TextNav nav_at(float px, float py) {
    return kbm::text_nav(s_texts.data(), s_text_count, px, py);
}

// Whether the pointer is on a text the menus show.
bool on_text(const Tick& t) {
    float sw = kbm::kScreenWidth;
    float sh = kbm::kScreenHeight;

    openrac_rac2_screen_size(&sw, &sh);
    return nav_at(t.in->pointer_x * sw, t.in->pointer_y * sh).hit >= 0;
}

// The mouse in a menu: the item under it (a text of a list) becomes the selected one, the d-pad
// stepping to it; a click on an item not yet selected waits for the selection and then confirms.
// Returns whether the mouse took the click (it is not the game's Cross now).
bool menu_mouse(const Tick& t, bool click) {
    // A clicked item the selection is on its way to: its steps, a few ticks apart, then Cross.
    if (s_click_pending) {
        // Wait between steps, so the menu follows each press.
        if (s_click_wait > 0) {
            --s_click_wait;
        } else if (s_pulses.idle()) {
            // Steps left press the d-pad; then Cross confirms if the click asked for it.
            if (s_click_left > 0 || s_click_confirm) {
                s_pulses.push(s_click_left > 0 ? s_click_step : kbm::kCross);
            }

            s_click_pending = s_click_left-- > 0;
            s_click_wait = kClickStepTicks;
        }
    }

    // A grid's frame on its way to a clicked cell, then the Quick Select ring's highlight to its
    // slot: the next press.
    take_sprites();
    std::uint16_t seek_press = 0;

    // Only one seek runs at a time: the grid's frame first, then the ring's highlight.
    if (s_grid.active()) {
        seek_press = s_grid.update(s_sprites.data(), s_sprite_count, s_pulses.idle());
    } else if (s_ring_seek.active()) {
        seek_press = s_ring_seek.update(s_sprites.data(), s_sprite_count, s_pulses.idle());
    }

    // A seek that wants a press this tick gets a whole one.
    if (seek_press != 0) {
        s_pulses.push(seek_press);
    }

    // The mouse has no say out of a menu, or when the player turned it off.
    if (!t.pointer || !s_set.menu_mouse) {
        s_map_over = false;
        s_map_drag = false;
        return false;
    }

    // A click or wheel on the map belongs to it, not to the menu.
    if (map_mouse(t, click)) {
        return true;
    }

    // The game's screen (512 x 416 on the NTSC disc; the size it keeps, should a disc differ).
    float sw = kbm::kScreenWidth;
    float sh = kbm::kScreenHeight;

    openrac_rac2_screen_size(&sw, &sh);
    const float px = t.in->pointer_x * sw;
    const float py = t.in->pointer_y * sh;
    const kbm::TextNav nav = nav_at(px, py);
    // Moved: the pointer's place changed (the motion delta is only kept while captured).
    const bool moved = std::abs(px - s_last_px) >= 0.5f || std::abs(py - s_last_py) >= 0.5f;

    s_last_px = px;
    s_last_py = py;

    // A click on a button icon in a text, or the rest of its line: that button.
    const std::uint16_t icon = kbm::prompt_button_at(s_spots.data(), s_spot_count, px, py);

    // The click is that icon's button.
    if (click && icon != 0) {
        s_pulses.push(icon);
        return true;
    }

    // A vendor: a click on an icon of the strip selects it (the d-pad's steps there), one on the
    // item's panel buys it (Cross); the rest of its screen takes no click.
    if (t.where == Context::Vendor) {
        const int steps = kbm::gc_strip_steps(s_strip.data(), s_strip_count, px, py);

        // A click on another icon steps the strip there; it buys nothing (no Cross after).
        if (click && steps != kbm::kGcNoIcon && steps != 0 && !s_click_pending) {
            s_click_pending = true;
            s_click_step = steps > 0 ? kbm::kRight : kbm::kLeft;
            s_click_left = std::abs(steps);
            s_click_wait = 0;
            s_click_confirm = false;
        } else if (click && kbm::gc_vendor_panel(px, py) && s_pulses.idle() && !s_click_pending) {
            s_pulses.push(kbm::kCross);
        }

        return click;
    }

    // A click on the item the selection is already walking to: Cross once it is there.
    if (click && nav.hit >= 0 && nav.hit == s_hover_target && s_click_pending && !s_click_confirm) {
        s_click_confirm = true;
        return true;
    }

    // A click on the selected item confirms it: a whole press, however short the click.
    if (click && nav.hit >= 0 && nav.hit == nav.selected && s_pulses.idle() && !s_click_pending) {
        s_pulses.push(kbm::kCross);
        return true;
    }

    // Over an item not selected: a click goes there and confirms; the mouse moved there steps.
    if (nav.hit >= 0 && nav.selected >= 0 && nav.hit != nav.selected) {
        // A click: walk there and confirm.
        if (click) {
            s_click_pending = true;
            s_click_step = nav.step;
            s_click_left = nav.steps;
            s_click_confirm = true;
            s_click_wait = 0;
            return true;
        }

        // The mouse moved onto it: the selection walks all the way there, a step at a time (not in
        // a list that scrolls: its items would move on under the mouse).
        if (moved && s_pulses.idle() && !s_click_pending && !nav.scrolls) {
            s_hover_target = nav.hit;
            s_click_pending = true;
            s_click_step = nav.step;
            s_click_left = nav.steps;
            s_click_confirm = false;
            s_click_wait = 0;
        }
    }

    // A button held from a grid's cell let go: on a slot of the Quick Select ring, the cell's
    // weapon goes there (dragged); on the cell it was pressed on, the cell is confirmed.
    const bool held = kbm::mouse_bind(s_set.binds, t, Action::MenuConfirm, false);

    // The button let go after a press on a grid's cell.
    if (s_dragging && !held) {
        s_dragging = false;
        const int slot = kbm::RingSeek::slot_at(s_sprites.data(), s_sprite_count, px, py);

        // Let go on a ring slot: the dragged weapon goes there.
        if (slot >= 0) {
            s_ring_seek.seek(slot);
        } else if (std::abs(px - s_drag_x) < kbm::kGridCellReach
                   && std::abs(py - s_drag_y) < kbm::kGridCellReach && s_grid.confirm()) {
            s_pulses.push(kbm::kCross);
        }

        return false;
    }

    // On no text: a slot of the Quick Select ring takes the grid's weapon (its highlight goes
    // there, then Cross); a grid's cell takes its frame there, confirmed when the button is let
    // go on it. Once the frame is known, the pointer moved onto a cell takes it there.
    if (nav.hit < 0 && click) {
        const int slot = kbm::RingSeek::slot_at(s_sprites.data(), s_sprite_count, px, py);

        // On a ring slot: the highlight goes there and the weapon is put in it.
        if (slot >= 0) {
            s_ring_seek.seek(slot);
            return true;
        }

        // On a grid's cell: its frame goes there, and a drag may start.
        if (s_grid.seek(s_sprites.data(), s_sprite_count, px, py, false)) {
            s_dragging = true;
            s_drag_x = px;
            s_drag_y = py;
            return true;
        }

        return false;
    }

    // The pointer moved onto a cell with the frame known: the frame follows it.
    if (nav.hit < 0 && moved && s_grid.known() && !s_dragging && !s_ring_seek.active()) {
        s_grid.seek(s_sprites.data(), s_sprite_count, px, py, false);
    }

    return false;
}

// ---- Weapons ----

// The hero's block: the item in his hand (s32).
constexpr std::uint32_t kHeroHeld = 0x1248u;
// How long an item the keys asked for stands for the one in hand while he takes it out, so that a
// second notch of the wheel goes on from it (a weapon switch takes about half a second).
constexpr std::uint32_t kAskedTicks = 30u;

// Item_Equip on this disc, null when the build has none (the keys then take nothing).
std::int32_t (*s_equip)(std::int32_t) = nullptr;
std::int32_t s_asked = 0;  // the item the keys asked for last, and the tick they did
std::uint32_t s_asked_tick = kNoTick;
// The item in hand at the last tick, and the one before it (Last weapon takes it).
std::int32_t s_seen_item = 0;
std::int32_t s_previous_item = 0;

// The item ids in the Quick Select's slots, 0 for an empty one.
std::array<std::int32_t, kbm::kQuickSelectSlots> quick_select_slots() {
    const openrac::Memory m = s_mod->memory();
    std::array<std::int32_t, kbm::kQuickSelectSlots> slots{};

    // Each slot is a 32-bit item id, one after another from the slots' address.
    for (std::size_t i = 0; i < slots.size(); ++i) {
        slots[i] = m.read<std::int32_t>(s_disc->quick_select + static_cast<std::uint32_t>(4 * i));
    }

    return slots;
}

// The number keys and the wheel: the item in a Quick Select slot, or the next one round, put in the
// hero's hand as the Quick Select does (Item_Equip; he takes it out on his next update). Only on
// foot, and not while the Quick Select is open (it picks the slot itself).
void weapons(const Tick& t) {
    // No Item_Equip on this disc, the Quick Select open, or not on foot: the keys take nothing.
    if (s_equip == nullptr || s_ring_open || t.touch == nullptr
        || std::string_view(t.touch) != "foot") {
        return;
    }

    const auto slots = quick_select_slots();
    const auto held = s_mod->memory().read<std::int32_t>(s_disc->hero + kHeroHeld);

    // The item before the one in hand, for Last weapon.
    if (held != s_seen_item) {
        // An empty hand is no weapon to go back to.
        if (s_seen_item != 0) {
            s_previous_item = s_seen_item;
        }

        s_seen_item = held;
    }

    // For the wheel, the item asked for and not yet in hand stands for the one in hand: two
    // notches go two on.
    const bool asking = s_asked != 0 && s_asked != held && s_asked_tick != kNoTick
                        && s_tick - s_asked_tick <= kAskedTicks;
    const std::int32_t current = asking ? s_asked : held;

    std::int32_t item = 0;

    // The first number key pressed this tick names its slot's item.
    for (int n = 0; n < kbm::kQuickSelectSlots && item == 0; ++n) {
        const auto a = static_cast<Action>(static_cast<int>(Action::Weapon1) + n);

        // Weapon1 to Weapon8 follow each other, one per slot.
        if (kbm::pressed_now(s_set.binds, t, a)) {
            item = slots[static_cast<std::size_t>(n)];
        }
    }

    // The wheel or the weapon keys: one slot on, one back, or neither.
    const int step = kbm::pressed_now(s_set.binds, t, Action::WeaponNext)   ? 1
                     : kbm::pressed_now(s_set.binds, t, Action::WeaponPrev) ? -1
                                                                            : 0;

    // No number key: the wheel takes the next item round from the one in hand.
    if (item == 0 && step != 0) {
        item = kbm::cycle_item(slots, current, step);
    }

    // Neither: Last weapon takes the item held before this one.
    if (item == 0 && kbm::pressed_now(s_set.binds, t, Action::WeaponLast)) {
        item = s_previous_item;
    }

    // An empty slot, or the item already in hand, changes nothing. An item asked for and not in
    // hand is asked for again: the hero drops a request made while he is still switching.
    if (item != 0 && (item != held || asking)) {
        s_equip(item);
        s_asked = item;
        s_asked_tick = s_tick;
    }
}

// ---- The camera behind Ratchet, and the aim ----

// The hero's block: his facing (the z of his rotation, radians: g_heroOrientVec + 8).
constexpr std::uint32_t kHeroYaw = 0x98u;
// How many ticks the camera's swing behind Ratchet lasts (as Ratchet & Clank's).
constexpr int kResetTicks = 30;
// How many ticks the aim's look takes to come in, and to go back out.
constexpr float kAimBlendTicks = 8.0f;
// The overlay's picture (openrac_overlay), and the aim's look on it: the vignette's bands, how far
// in from the edges they reach and how dark the outermost is (of 255).
constexpr float kPictureWidth = 512.0f;
constexpr float kPictureHeight = 448.0f;
constexpr int kVignetteBands = 12;
constexpr float kVignetteReach = 0.2f;
constexpr float kVignetteAlpha = 150.0f;

int s_reset_ticks = 0;     // the swing behind Ratchet still to run (follow_mouse)
bool s_aiming = false;     // Aim held on foot this tick (it holds L1: the first-person view)
float s_aim_blend = 0.0f;  // the aim's look on the picture: 0 none, 1 all of it
bool s_vignette = true;    // setting aim_vignette
// Aim toggles (setting aim_toggle) rather than holding, and is on now; the mouse's share of its
// sensitivity while aiming (aim_sensitivity).
bool s_aim_toggle = false;
bool s_aim_on = false;
float s_aim_sensitivity = 1.0f;
// Dodge: the tick of the flip under way (-1 none), and the way it goes (the left stick).
int s_dodge_tick = -1;
float s_dodge_x = 0.0f;
float s_dodge_y = 0.0f;
// How many ticks a dodge holds the strafe and the way, and on which it presses jump.
constexpr int kDodgeTicks = 8;
constexpr int kDodgeJumpFrom = 1;
constexpr int kDodgeJumpTo = 2;
// Strafe while firing (setting strafe_fire): 0 off, 1 while firing and a moment after, 2 always on
// foot; the ticks the strafe still lasts after the last shot, and how many it lasts.
int s_strafe_fire = 0;
int s_strafe_left = 0;
int s_strafe_ticks = 30;
// How long the strafe lasts after the last shot, in seconds.
constexpr float kStrafeAfterFiring = 0.5f;

// `v` with its part along the unit `up` taken out: its direction about the camera's axis.
kbm::Vec3 level_part(kbm::Vec3 v, kbm::Vec3 up) {
    return kbm::minus(v, kbm::scaled(up, kbm::dot(v, up)));
}

// The camera's swing behind Ratchet: the eye it wants and the one it eases towards turned about the
// camera's axis by a share of the angle left, each tick, so that the eye is behind him (opposite
// the way he faces) as the swing ends. The camera's turn lock stops it, as it stops the stick.
void swing_behind(std::array<kbm::Vec3, 2>& offsets, kbm::Vec3 up, bool turn_locked) {
    const float yaw = s_mod->memory().read<float>(s_disc->hero + kHeroYaw);

    // The game locks the turn, or his facing is no number: the swing stops.
    if (turn_locked || !std::isfinite(yaw)) {
        s_reset_ticks = 0;
        return;
    }

    const kbm::Vec3 behind = level_part({-std::cos(yaw), -std::sin(yaw), 0.0f}, up);
    const kbm::Vec3 now = level_part(offsets[0], up);
    const float angle = std::atan2(kbm::dot(kbm::cross(now, behind), up), kbm::dot(now, behind));
    const float share = angle / static_cast<float>(s_reset_ticks);

    // Turn the wanted eye and the eased one alike, so they stay together.
    for (kbm::Vec3& o : offsets) {
        o = kbm::rotate(o, up, share);
    }

    --s_reset_ticks;
}

// Whether the aim's vignette is on and its look is partly in.
bool aim_overlay_active() {
    return s_vignette && s_aim_blend > 0.0f;
}

// The aim on the picture, once a frame while Aim is held or its look fades (openrac_api.on_overlay):
// the picture's edges darkened in bands, deeper as the look comes in (aim_vignette). The crosshair is
// the game's own, in first person.
void draw_aim(const openrac_overlay* o) {
    // No overlay, or the vignette off or faded out: nothing to draw.
    if (o == nullptr || !aim_overlay_active()) {
        return;
    }

    const float b = s_aim_blend;
    const float eased = b * b * (3.0f - 2.0f * b);
    const float sx = kPictureWidth * kVignetteReach / static_cast<float>(kVignetteBands);
    const float sy = kPictureHeight * kVignetteReach / static_cast<float>(kVignetteBands);

    // Each band, from the edge inward, a little lighter than the one outside it.
    for (int i = 0; i < kVignetteBands; ++i) {
        const float out = 1.0f - static_cast<float>(i) / static_cast<float>(kVignetteBands);
        const auto alpha = static_cast<std::uint32_t>(kVignetteAlpha * eased * out * out);
        const float dx = sx * static_cast<float>(i);
        const float dy = sy * static_cast<float>(i);
        const float w = kPictureWidth - 2.0f * dx;
        const float h = kPictureHeight - 2.0f * dy - 2.0f * sy;

        o->rect(o->context, dx, dy, w, sy, alpha);
        o->rect(o->context, dx, kPictureHeight - dy - sy, w, sy, alpha);
        o->rect(o->context, dx, dy + sy, sx, h, alpha);
        o->rect(o->context, kPictureWidth - dx - sx, dy + sy, sx, h, alpha);
    }
}

// The tick's pad from the keyboard and mouse.
void step(const openrac_input* in, std::uint16_t pad_buttons, bool pad_look) {
    Tick t;

    t.in = in;
    const char* hints[OPENRAC_TOUCH_HINTS_MAX] = {};

    // No touch hook, or no context from it: where the game is stays unknown.
    if (openrac_game_touch == nullptr || openrac_game_touch(&t.touch, hints) < 0) {
        t.touch = nullptr;
    }

    t.where = kbm2::context_of(t.touch);
    const bool play = t.where == Context::Play;

    kbm::where_mouse_counts(t);
    s_capture.update(*s_mod, s_set.capture, play, in);

    const Context before = s_latch.last;
    kbm::ActionSet held = s_latch.filter(t.where, kbm::actions_held(s_set.binds, t));

    // A new context drops every press and seek still queued from the last one.
    if (before != t.where) {
        s_pulses.clear();
        s_click_pending = false;
        s_grid.reset();
        s_ring_seek.reset();
        s_dragging = false;
    }

    openrac_rac2_ui_quads_tick();
    take_texts();
    take_spots();
    take_map();

    // Out of play the mouse points at the menus' items; a click it takes is not the game's Cross
    // while its button stays down.
    // Going back, or a key's step, ends a clicked item's (or grid cell's, or ring slot's) way
    // there: its Cross must not land on the page gone back to, or on another item.
    const kbm::ActionSet cancels = kbm::bit(Action::MenuBack) | kbm::bit(Action::Pause)
                                   | kbm::bit(Action::MenuUp) | kbm::bit(Action::MenuDown)
                                   | kbm::bit(Action::MenuLeft) | kbm::bit(Action::MenuRight);

    // Going back, a pause, or a key's step stops any click, seek or drag on its way.
    if ((held & cancels) != 0) {
        s_click_pending = false;
        s_grid.reset();
        s_ring_seek.reset();
        s_dragging = false;
    }

    // Going back: the steps still queued would move the page gone back to.
    if ((held & (kbm::bit(Action::MenuBack) | kbm::bit(Action::Pause))) != 0 && !play) {
        s_pulses.clear();
    }

    // Out of play the mouse points at menus; in play any menu seek is dropped.
    if (!play) {
        const bool click = t.pointer && kbm::mouse_bind(s_set.binds, t, Action::MenuConfirm, true);
        // In a dialog a click no item takes presses nothing: Cross could answer yes. Nor in a
        // menu's list: a click beside the items does not confirm the selected one.
        const bool taken = menu_mouse(t, click);

        const bool beside = click
                            && (t.where == Context::Dialog
                                || (t.where == Context::Menu && s_set.menu_mouse
                                    && list_texts() >= 3 && !on_text(t)));
        s_click_held = taken || beside || s_click_held;

        // The click's button is still down: its confirm presses nothing.
        if (s_click_held && kbm::mouse_bind(s_set.binds, t, Action::MenuConfirm, false)) {
            held &= ~kbm::bit(Action::MenuConfirm);
        } else {
            s_click_held = false;
        }
    } else {
        s_click_pending = false;
        s_grid.reset();
        s_ring_seek.reset();
        s_dragging = false;
    }

    kbm::Virtual v;
    // A dialog: Escape goes back (Triangle), never Cross, which could answer yes.
    const bool dialog_escape = t.where == Context::Dialog && (held & kbm::bit(Action::Pause)) != 0;

    v.held = kbm::buttons_for(t.where, dialog_escape ? held & ~kbm::bit(Action::Pause) : held, -1);

    // Escape in a dialog is Triangle, which goes back.
    if (dialog_escape) {
        v.held = static_cast<std::uint16_t>(v.held | kbm::kTriangle);
    }

    // The ship swaps Square and Circle, so the fire key keeps firing.
    if (kbm2::is_ship(t.touch)) {
        v.held = kbm2::ship_swap(v.held);
    }

    // The title's "Press Start": confirming presses Start as well (not in its menus).
    if (kbm2::confirm_presses_start(t.touch, list_texts())
        && (held & (kbm::bit(Action::MenuConfirm) | kbm::bit(Action::Jump))) != 0) {
        v.held = static_cast<std::uint16_t>(v.held | kbm::kStart);
    }

    // Out of play the menu directions step by pulses; in play none are left queued.
    if (!play) {
        s_dirs.step(s_set.binds, t, held, !s_map_over, s_pulses, v);
    } else {
        s_pulses.clear();
    }

    // The Quick Select: Triangle held while its bind is, the mouse pointing the left stick.
    const bool ring = play && (held & kbm::bit(Action::QuickSelect)) != 0;

    // The ring opens with its pointer at the middle.
    if (ring && !s_ring_open) {
        s_ring.reset();
    }

    s_ring_open = ring;
    kbm::left_stick(t, held, ring, s_set, s_ring, s_keys, v);
    weapons(t);

    // Aim held on foot presses L1: the first-person view, where the shots go where it looks; that
    // view turns with the left stick as well, so the movement keys leave it alone meanwhile, and
    // Ratchet aims where he stands, as with L1 on a pad.
    // With aim_toggle a press of Aim aims and another stops; leaving the foot ends it.
    const bool aim_here = t.touch != nullptr && std::string_view(t.touch) == "foot" && !ring;
    const bool aim_held = (held & kbm::bit(Action::Aim)) != 0;

    // Without aim_toggle, or off foot, no toggle stays on; else a press of Aim flips it.
    if (!s_aim_toggle || !aim_here) {
        s_aim_on = false;
    } else if (kbm::pressed_now(s_set.binds, t, Action::Aim)) {
        s_aim_on = !s_aim_on;
    }

    s_aiming = aim_here && (s_aim_toggle ? s_aim_on : aim_held);

    // Aim's own button on foot: L1 follows the aim state, not the held key alone.
    if (aim_here) {
        // buttons_for pressed L1 for a held Aim: on foot the aim's own button is set here instead.
        if (aim_held && (held & kbm::bit(Action::FirstPerson)) == 0) {
            v.held = static_cast<std::uint16_t>(v.held & ~kbm::kL1);
        }

        // Aiming holds L1, the first-person view.
        if (s_aiming) {
            v.held = static_cast<std::uint16_t>(v.held | kbm::kL1);
        }
    }

    // The first-person view turns with the left stick, so the movement keys leave it alone.
    if (s_aiming) {
        v.left_x = 0.0f;
        v.left_y = 0.0f;
    }

    // Dodge: on foot, not aiming, a flip the way the movement keys go (back when
    // none is held): Going Commando's strafe held with that way, and jump pressed a tick in, as a
    // pad's L2, stick and Cross make a side, back or front flip.
    if (aim_here && !s_aiming && s_dodge_tick < 0
        && kbm::pressed_now(s_set.binds, t, Action::Dodge)) {
        const auto on = [&](Action a) {
            return (held & kbm::bit(a)) != 0 ? 1.0f : 0.0f;
        };
        s_dodge_x = on(Action::MoveRight) - on(Action::MoveLeft);
        s_dodge_y = on(Action::MoveBack) - on(Action::MoveForward);

        // No movement key held: the flip goes back.
        if (s_dodge_x == 0.0f && s_dodge_y == 0.0f) {
            s_dodge_y = 1.0f;
        }

        s_dodge_tick = 0;
    }

    // Leaving the foot ends a flip under way.
    if (s_dodge_tick >= 0 && !aim_here) {
        s_dodge_tick = -1;
    }

    // A flip under way holds the strafe and its way for kDodgeTicks ticks.
    if (s_dodge_tick >= 0) {
        v.held = static_cast<std::uint16_t>(v.held | kbm::kL2);

        // Jump goes in a tick after the strafe, as a pad's flip does.
        if (s_dodge_tick >= kDodgeJumpFrom && s_dodge_tick <= kDodgeJumpTo) {
            v.held = static_cast<std::uint16_t>(v.held | kbm::kCross);
        }

        v.left_x = s_dodge_x;
        v.left_y = s_dodge_y;

        // The flip's ticks are over.
        if (++s_dodge_tick >= kDodgeTicks) {
            s_dodge_tick = -1;
        }
    }

    // Strafe while firing (setting strafe_fire): on foot, not aiming, while Fire is held and a moment
    // after (or always), L2 is held too, Going Commando's strafe: Ratchet faces where the camera
    // looks and the movement keys move him sideways and back, as in modern shooters.
    const bool strafes_here =
        t.touch != nullptr && std::string_view(t.touch) == "foot" && !ring && !s_aiming;

    // Fire held refills the strafe's time; off foot it ends; else it runs down.
    if (strafes_here && (held & kbm::bit(Action::Fire)) != 0) {
        s_strafe_left = s_strafe_ticks;
    } else if (!strafes_here) {
        s_strafe_left = 0;
    } else if (s_strafe_left > 0) {
        --s_strafe_left;
    }

    // strafe_fire 2 strafes always on foot, 1 while the time after firing lasts.
    if (strafes_here && (s_strafe_fire == 2 || (s_strafe_fire == 1 && s_strafe_left > 0))) {
        v.held = static_cast<std::uint16_t>(v.held | kbm::kL2);
    }

    // The first-person camera ran lately (L1's view, the first-person mode): the mouse turns it.
    const bool aligned = s_aligned_tick != kNoTick && s_tick - s_aligned_tick <= kFollowSeenTicks;
    // The gyro aims (core.hpp): "only while aiming" is a strafe, L2 or R2 held, or first person.
    const bool aiming = aligned || ((v.held | pad_buttons) & (kbm::kL2 | kbm::kR2)) != 0;
    const kbm::GyroLook gyro = ring ? kbm::GyroLook{} : kbm::gyro_look(t, s_set, aiming);

    s_gyro_on = gyro.on;
    s_mouse_counts = t.play;
    // The mouse counts with the cursor captured in play; the gyro wherever it aims.
    const bool looks = (t.play || gyro.on) && !ring && !pad_look;
    // While aiming the mouse turns by its share of the sensitivity (aim_sensitivity).
    const float mouse_scale = s_aiming ? s_aim_sensitivity : 1.0f;
    const float dx = (t.play ? in->mouse_dx * mouse_scale : 0.0f) + gyro.dx;
    const float dy = (t.play ? in->mouse_dy * mouse_scale : 0.0f) + gyro.dy;

    // In play with the cursor captured the mouse turns the follow camera itself (follow_mouse),
    // and is the right stick for any other camera; the pad's own stick wins.
    const bool follow = s_follow_tick != kNoTick && s_tick - s_follow_tick <= kFollowSeenTicks;

    // The camera's reset: the swing behind Ratchet (follow_mouse), the tilt let go for the game to
    // level. The mouse turning sideways, the pad's stick or leaving the follow camera stops it.
    if (play && follow && kbm::pressed_now(s_set.binds, t, Action::CameraReset)) {
        s_reset_ticks = kResetTicks;
        s_tilt.held = false;
    }

    // Out of play, off the follow camera, the pad's stick or a sideways turn stops the reset.
    if (!play || !follow || pad_look || dx != 0.0f) {
        s_reset_ticks = 0;
    }

    // The aim's look on the picture comes in over a few ticks (draw_aim), and goes as it is let go.
    s_aim_blend = kbm::clamp(s_aim_blend + (s_aiming ? 1.0f : -1.0f) / kAimBlendTicks, 0.0f, 1.0f);
    s_pad_look = pad_look;
    s_aims = looks && aligned;
    s_follows = looks && follow && !aligned;

    // One camera takes the mouse's motion: first person, the follow camera, or the right stick.
    if (s_aims) {
        s_aim_dx += dx;
        s_aim_dy += dy;
        s_follow_dx = 0.0f;
        s_follow_dy = 0.0f;
        s_look.reset();
    } else if (s_follows) {
        s_follow_dx += dx;
        s_follow_dy += dy;
        s_look.reset();
    } else {
        s_follow_dx = 0.0f;
        s_follow_dy = 0.0f;
        s_aim_dx = 0.0f;
        s_aim_dy = 0.0f;
        s_tilt.held = s_tilt.held && (t.play || gyro.on) && !pad_look;

        // Any other camera gets the mouse as the right stick; out of play the stick rests.
        if (looks) {
            s_look.step(dx, dy, false, s_set.look);
            v.right_x = s_look.x;
            v.right_y = s_look.y;
        } else if (!play) {
            s_look.reset();
        }
    }

    s_pad = v;
    kbm::paint_prompts(
        *s_mod,
        s_painter,
        s_mod->relocate(s_disc->font_bank),
        s_mod->relocate(s_disc->font_table),
        s_set,
        kbm2::prompt_actions(t.touch)
    );
}

// Reads the three floats at guest address `a` as a vector.
kbm::Vec3 read_vec(std::uint32_t a) {
    const openrac::Memory m = s_mod->memory();

    return {m.read<float>(a), m.read<float>(a + 4u), m.read<float>(a + 8u)};
}

// Writes `v` as three floats at guest address `a`.
void write_vec(std::uint32_t a, kbm::Vec3 v) {
    openrac::Memory m = s_mod->memory();

    m.write<float>(a, v.x);
    m.write<float>(a + 4u, v.y);
    m.write<float>(a + 8u, v.z);
}

// The follow camera, before it turns by the stick (follow_mouse.h): the eye it wants and the
// one it eases towards turned and tilted alike by the mouse's motion (kbm::turn_orbit), so the
// view turns at once; the tilt held through the game's own target (the stick state and the value
// it tilts by, after the game's invert option). The camera's locks stop the mouse as they stop
// the stick. While the camera's reset runs they swing behind Ratchet instead (swing_behind),
// whatever turns the camera.
void follow_mouse(std::uint32_t camera, std::uint32_t turn, std::uint32_t tilt) {
    (void)turn;
    s_follow_tick = s_tick;
    const float dx = s_follow_dx;
    const float dy = s_follow_dy;

    s_follow_dx = 0.0f;
    s_follow_dy = 0.0f;
    openrac::Memory m = s_mod->memory();
    const std::uint32_t data = m.read<std::uint32_t>(camera + 0x70u);
    float up[3] = {0.0f, 0.0f, 1.0f};

    // Camera data outside RAM, or no follow axis this tick: no turn, and no tilt or reset held.
    if (data < 0x00100000u || data >= kRamBytes - 0x200u || openrac_rac2_follow_axis(up) == 0) {
        s_tilt.held = false;
        s_reset_ticks = 0;
        return;
    }

    s_follow_up = kbm::unit_or({up[0], up[1], up[2]}, kbm::kWorldUp);
    const std::int32_t locks = m.read<std::int32_t>(data + kFollowLocks);
    const float range = openrac_rac2_follow_tilt_range();

    s_follow_locks.turn = (locks & 1) != 0;
    s_follow_locks.tilt = (locks & 2) != 0 || !(range > 0.1f && range < 1.5f);
    s_follow_range = s_follow_locks.tilt ? 0.0f : range;

    std::array<kbm::Vec3, 2> offsets =
        {read_vec(data + kFollowWanted), read_vec(data + kFollowEye)};
    bool moved = false;

    // The reset swings the camera behind Ratchet; else the mouse turns it.
    if (s_reset_ticks > 0) {
        swing_behind(offsets, s_follow_up, s_follow_locks.turn);
        moved = true;
    } else if (s_follows) {
        moved = kbm::turn_orbit(
            offsets.data(), 2, s_follow_up, range, s_follow_locks, dx, dy, s_set.look, s_tilt
        );
        s_tick_yaw += s_follow_locks.turn ? 0.0f : kbm::DirectLook::yaw(dx, dy, s_set.look);
    }

    // Write the turned offsets back only when they changed.
    if (moved) {
        write_vec(data + kFollowWanted, offsets[0]);
        write_vec(data + kFollowEye, offsets[1]);
    }

    // The mouse does not turn the camera now: it holds no tilt.
    if (!s_follows) {
        s_tilt.held = false;
        return;
    }

    // The held tilt is the game's target: the stick state at it, at rest, and the value it tilts by.
    if (s_tilt.held) {
        const float w = kbm::follow_target_of(s_tilt.elevation, range);

        m.write<float>(data + kFollowTiltTarget, w);
        m.write<float>(data + kFollowTiltSpeed, 0.0f);
        m.write<float>(tilt, kbm::follow_stick_for(w, false));
    }
}

// The first-person camera, after it turned by the stick (follow_mouse.h): its view turned by
// the mouse's motion about the hero's up and tilted about its side, within the game's tilt limit,
// its tilt kept with it; then its side and up rows built again from the view, as the game does.
// The game's locks stop the mouse as they stop the stick.
void aligned_mouse(
    std::uint32_t camera, std::uint32_t state, const float up[3], int turn_locked, int tilt_locked
) {
    s_aligned_tick = s_tick;
    const float dx = s_aim_dx;
    const float dy = s_aim_dy;

    s_aim_dx = 0.0f;
    s_aim_dy = 0.0f;
    s_aligned_up = kbm::unit_or({up[0], up[1], up[2]}, kbm::kWorldUp);
    s_aligned_locks.turn = turn_locked != 0;
    s_aligned_locks.tilt = tilt_locked != 0;

    // Not aiming, no motion, or the camera or state outside RAM: the game's view stands.
    if (!s_aims || (dx == 0.0f && dy == 0.0f) || camera < 0x00100000u || camera >= kRamBytes - 0x40u
        || state < 0x00100000u || state >= kRamBytes - 0x20u) {
        return;
    }

    openrac::Memory m = s_mod->memory();
    const kbm::Vec3 u = s_aligned_up;
    kbm::Vec3 view = kbm::unit_or(read_vec(camera), {1.0f, 0.0f, 0.0f});

    // A sideways motion turns the view about the hero's up, unless the game locks the turn.
    if (dx != 0.0f && !s_aligned_locks.turn) {
        const float yaw = kbm::DirectLook::yaw(dx, dy, s_set.look);

        view = kbm::rotate(view, u, yaw);
        s_tick_yaw += yaw;
    }

    const float tilt = m.read<float>(state + kAlignedTilt);

    // An up or down motion tilts the view, unless the game locks the tilt.
    if (dy != 0.0f && !s_aligned_locks.tilt && std::isfinite(tilt)) {
        // Looking down lowers the view: a turn about its side (view x up) looks up.
        const float now = kbm::clamp(
            tilt - kbm::DirectLook::pitch(dx, dy, s_set.look), -kAlignedTiltLimit, kAlignedTiltLimit
        );
        const kbm::Vec3 side = kbm::unit_or(kbm::cross(view, u), {0.0f, -1.0f, 0.0f});

        view = kbm::rotate(view, side, now - tilt);
        m.write<float>(state + kAlignedTilt, now);
    }

    // The rows as the game builds them (cam_aligned_update_from_input): its side is up x view, the
    // way its FastVecCross takes its operands, and its up view x side. The hero's aim copies them
    // (his block +0x730): the side the other way round put his gun on his other side, and its sound
    // with it, each tick the mouse turned the view.
    view = kbm::unit_or(view, {1.0f, 0.0f, 0.0f});
    const kbm::Vec3 side = kbm::unit_or(kbm::cross(u, view), {0.0f, 1.0f, 0.0f});

    write_vec(camera, view);
    write_vec(camera + 0x10u, side);
    write_vec(camera + 0x20u, kbm::cross(view, side));
}

// The turn the next tick makes for mouse motion it has not read yet (frontend/mouse_turn.h), while
// the mouse turns the follow camera or the first-person camera itself, with Low-latency mouse
// camera on (else the frames are the interpolated camera).
bool picture_turn(float dx, float dy, openrac::frontend::MouseTurn* out) {
    const float tick_yaw = s_tick_yaw;

    s_tick_yaw = 0.0f;

    // No mod, Low-latency mouse camera off, no camera the mouse turns, the pad's stick, or a reset.
    if (s_mod == nullptr || !s_set.low_latency || (!s_follows && !s_aims) || s_pad_look
        || s_reset_ticks > 0) {
        return false;
    }

    kbm::add_pending_gyro(s_gyro_on, s_mouse_counts, s_set, dx, dy);

    // The first-person camera turns about the hero's up, within the game's tilt limit.
    if (s_aims) {
        kbm::direct_turn(
            dx, dy, s_set.look, s_aligned_up, s_aligned_locks, kAlignedTiltLimit, true, out
        );
        out->tick_yaw = tick_yaw;
        return true;
    }

    const float limit = s_follow_range > 0.0f ? kbm::follow_max_elevation(s_follow_range) : 0.0f;

    kbm::direct_turn(dx, dy, s_set.look, s_follow_up, s_follow_locks, limit, false, out);
    out->tick_yaw = tick_yaw;

    return true;
}

// Takes the host's pad read for `port`: fills the `size` bytes of `report` from this tick's keys
// and mouse.
void on_pad(int port, std::uint8_t* report, int size) {
    kbm::on_pad(
        *s_mod, port, report, size, s_tick, s_pad, [](const openrac_input* in, kbm::PadState pad) {
            step(in, pad.buttons, pad.look);
        }
    );
}

// The game's ticks a second: the PAL disc's 50, the others' 60.
float ticks_per_second(const openrac::Mod& mod) {
    return mod.version() == "pal" ? 50.0f : 60.0f;
}

// Reads the settings into the mod's state, at load and when they change.
void read_settings(openrac::Mod& mod) {
    s_set = kbm::read_settings(mod, ticks_per_second(mod));
    s_vignette = mod.setting<bool>("aim_vignette");
    s_aim_toggle = mod.setting<bool>("aim_toggle");
    const auto sensitivity = static_cast<float>(mod.setting<double>("aim_sensitivity"));

    // An aim sensitivity of zero or less falls back to the full one.
    s_aim_sensitivity = sensitivity > 0.0f ? sensitivity : 1.0f;
    const std::string strafe = mod.setting<std::string>("strafe_fire");

    // strafe_fire's text: "always" is 2, "firing" 1, anything else off.
    s_strafe_fire = strafe == "always" ? 2 : strafe == "firing" ? 1 : 0;
    s_strafe_ticks = static_cast<int>(std::lround(kStrafeAfterFiring * ticks_per_second(mod)));
}

// ---- The keyboard and mouse's page in the pause menu ----

// A row of the pause menu's Options list, Keyboard and mouse (the game's own Controls row is the
// pad's), opening the page (the port draws it in a copy of the game's Camera page): the device, the
// mouse's settings, the camera's distance, the key icons, the keys' preset, an Aim and combat page,
// a page of keys and the reset. The keys' page opens a page for each group of keys,
// where choosing an action takes the next key, mouse button or wheel notch for it (Escape keeps
// the one it had). Each change is the setting's, saved as the launcher's are, and read again at once.
namespace controls = kbm::controls;

// The pause menu's pages: the main one, the keys', the Aim and combat one, one per group of keys.
openrac::UiPage s_page_main;
openrac::UiPage s_page_keys;
openrac::UiPage s_page_combat;
std::array<openrac::UiPage, controls::kKeyPages.size()> s_page_group;
// A key being taken: the page of keys and its row, -1 for none, and whether every key and button
// has been let go since the press that chose the row (that press is not the one taken).
int s_capture_page = -1;
int s_capture_row = -1;
bool s_capture_armed = false;
// The preset a question waits on, -1 for none.
int s_pending_preset = -1;

// What a question on the page asks: reset everything, or take a preset.
constexpr std::uint32_t kAskReset = 1u;
constexpr std::uint32_t kAskPreset = 2u;

// The page's rows, and its Aim and combat page's.
enum MainRow : int {
    kRowDevice,
    kRowSensitivity,
    kRowSensitivityY,
    kRowInvert,
    kRowTilt,
    kRowIcons,
    kRowPreset,
    kRowCombat,
    kRowKeys,
    kRowReset,
};

enum CombatRow : int {
    kRowAimToggle,
    kRowAimSensitivity,
    kRowVignette,
    kRowStrafe,
};

// The text of a setting presets name besides the keys (controls::kPresetSettings), as it is now.
std::string_view preset_setting_now(std::string_view key) {
    // strafe_fire is the one setting a preset names besides the keys.
    if (key == "strafe_fire") {
        return s_strafe_fire == 2 ? "always" : s_strafe_fire == 1 ? "firing" : "off";
    }

    return "";
}

// A choice of Off and On.
openrac::UiItem switch_of(const char* label, bool on) {
    return openrac::UiItem::choice_of(label, {"Off", "On"}, on ? 1u : 0u);
}

// A setting's steps, the value now chosen.
openrac::UiItem choice_of_steps(const char* label, const controls::Steps& steps, float value) {
    controls::StepChoices c = controls::step_choices(steps, value);

    return openrac::UiItem::choice_of(label, std::move(c.labels), c.chosen);
}

// The page as the settings are now. A preset's row shows Custom first when the keys are as
// none of them.
openrac::UiContent main_content() {
    openrac::UiContent c;

    c.title = "Keyboard and mouse";
    // The Device row: Auto for no device set, then keyboard and mouse, then gamepad.
    const std::uint32_t device = s_set.prompt_device < 0 ? 0u : s_set.prompt_device == 1 ? 1u : 2u;

    c.items.push_back(
        openrac::UiItem::choice_of("Device", {"Auto", "Keyboard and mouse", "Gamepad"}, device)
    );
    c.items.push_back(
        choice_of_steps("Mouse sensitivity", controls::kSensitivitySteps, s_set.look.sensitivity)
    );
    c.items.push_back(choice_of_steps(
        "Vertical sensitivity", controls::kSensitivitySteps, s_set.look.sensitivity_y
    ));
    c.items.push_back(switch_of("Invert vertical", s_set.look.invert_y));
    c.items.push_back(
        openrac::UiItem::choice_of(
            "Camera tilt", {"Stays", "Levels out"}, s_set.look.pitch_holds ? 0u : 1u
        )
    );
    c.items.push_back(switch_of("Key icons", s_set.prompts));
    std::vector<std::string> presets;
    const int preset = controls::preset_matching(s_set.binds, preset_setting_now);

    // Keys that match no preset show Custom, chosen, ahead of the presets.
    if (preset < 0) {
        presets.emplace_back("Custom");
    }

    // Every preset in its order, after Custom when it shows.
    for (const controls::Preset& p : controls::kPresets) {
        presets.emplace_back(p.name);
    }

    c.items.push_back(
        openrac::UiItem::choice_of(
            "Keys", std::move(presets), preset < 0 ? 0u : static_cast<std::uint32_t>(preset)
        )
    );
    c.items.push_back(openrac::UiItem::button("Aim and combat"));
    c.items.push_back(openrac::UiItem::button("Change keys"));
    c.items.push_back(openrac::UiItem::button("Reset to defaults"));

    return c;
}

// The Aim and combat page as the settings are now.
openrac::UiContent combat_content() {
    openrac::UiContent c;

    c.title = "Aim and combat";
    c.items.push_back(
        openrac::UiItem::choice_of("Aim", {"Hold", "Toggle"}, s_aim_toggle ? 1u : 0u)
    );
    c.items.push_back(
        choice_of_steps("Aim sensitivity", controls::kAimSensitivitySteps, s_aim_sensitivity)
    );
    c.items.push_back(switch_of("Vignette while aiming", s_vignette));
    c.items.push_back(
        openrac::UiItem::choice_of(
            "Strafe while firing",
            {"Off", "While firing", "Always"},
            static_cast<std::uint32_t>(s_strafe_fire)
        )
    );

    return c;
}

// The page of keys `group`, the row taking a key saying so.
openrac::UiContent group_content(int group) {
    const controls::KeyPage& page = controls::kKeyPages[static_cast<std::size_t>(group)];
    openrac::UiContent c;

    c.title = page.title;

    // One row per action of the group, its keys or the prompt while it takes one.
    for (std::size_t row = 0; row < page.count; ++row) {
        const Action a = page.actions[row];
        const bool taking = s_capture_page == group && s_capture_row == static_cast<int>(row);

        c.items.push_back(
            openrac::UiItem::button(
                std::string(controls::action_name(a)) + ": "
                + (taking ? "press a key (Esc: keep)" : controls::binds_label(s_set.binds.of(a)))
            )
        );
    }

    return c;
}

// Puts `content` on `page`, which the port refuses only for a page that is not the mod's.
void show(const openrac::UiPage& page, const openrac::UiContent& content) {
    // A page that is not the mod's throws; the menu then stays as it was and the port logs it.
    try {
        page.set(content);
    } catch (const openrac::Error& e) {
        s_mod->warn(std::string("the pause menu's page: ") + e.what());
    }
}

// Sets action `a`'s binds' setting.
void write_binds(Action a, const kbm::Binds& binds) {
    s_mod->set_setting(kbm::kActions[static_cast<std::size_t>(a)].key, controls::binds_text(binds));
}

// Every action's keys, and the other settings presets name, as preset `p` has them.
void apply_preset(int p) {
    const controls::Preset& preset = controls::kPresets[static_cast<std::size_t>(p)];

    // Every action's keys as the preset has them.
    for (int a = 0; a < kbm::kActionCount; ++a) {
        const auto action = static_cast<Action>(a);

        s_mod->set_setting(
            kbm::kActions[static_cast<std::size_t>(a)].key,
            std::string(controls::preset_text(preset, action))
        );
    }

    // The other settings a preset names, such as strafe_fire.
    for (const controls::PresetValue& s : controls::kPresetSettings) {
        s_mod->set_setting(s.key, std::string(controls::preset_setting(preset, s.key)));
    }
}

// The keys and every setting the page shows back to their defaults.
void reset_all() {
    apply_preset(0);

    // Every setting the page shows, by the type its default's text has.
    for (const controls::PresetValue& v : controls::kPageDefaults) {
        const std::string_view value = v.value;

        // A true or false text is a switch; a number with a point is a float; the rest is text.
        if (value == "true" || value == "false") {
            s_mod->set_setting(v.key, value == "true");
        } else if (value.find('.') != std::string_view::npos) {
            s_mod->set_setting(v.key, std::stod(std::string(value)));
        } else {
            s_mod->set_setting(v.key, std::string(value));
        }
    }
}

// No key being taken.
void end_capture() {
    s_capture_page = -1;
    s_capture_row = -1;
    s_capture_armed = false;
}

// The page's events: a choice stepped is its setting's new value at once; Change keys
// opens the keys' page; the reset and a preset over the player's own keys ask first.
void main_event(const openrac::UiPage& page, const openrac::UiEvent& e) {
    // The page opening: fill it as the settings are now.
    if (e.is(OPENRAC_UI_SHOW)) {
        show(page, main_content());
        return;
    }

    // A button row opens its page, or asks before the reset.
    if (e.is(OPENRAC_UI_CHOOSE)) {
        // Aim and combat and Change keys open their pages; Reset asks first.
        if (e.item() == kRowCombat) {
            s_page_combat.open();
        } else if (e.item() == kRowKeys) {
            s_page_keys.open();
        } else if (e.item() == kRowReset) {
            page.confirm("Every key and setting here to its default?", kAskReset);
        }

        return;
    }

    // The answer to a question: yes (1) does what it asked, then the page shows the result.
    if (e.is(OPENRAC_UI_ANSWER)) {
        // Yes to the reset, or to the preset waiting on it.
        if (e.value() == 1 && e.tag() == kAskReset) {
            reset_all();
        } else if (e.value() == 1 && e.tag() == kAskPreset && s_pending_preset >= 0) {
            apply_preset(s_pending_preset);
        }

        s_pending_preset = -1;
        read_settings(*s_mod);
        show(page, main_content());
        return;
    }

    // Only a choice stepped changes a setting from here on.
    if (!e.is(OPENRAC_UI_CHANGE)) {
        return;
    }

    const int v = e.value();

    // Each row's choice sets its setting.
    switch (e.item()) {
        case kRowDevice:  // Auto, keyboard or gamepad; the mouse works beside all but the gamepad
            s_mod->set_setting(
                "prompt_device",
                std::string(
                    v == 0   ? "auto"
                    : v == 1 ? "keyboard"
                             : "gamepad"
                )
            );
            s_mod->set_setting("mouse_with_gamepad", v != 2);
            break;
        case kRowSensitivity:  // One of the sensitivity steps
            s_mod->set_setting(
                "mouse_sensitivity",
                controls::step_value(controls::kSensitivitySteps, s_set.look.sensitivity, v)
            );
            break;
        case kRowSensitivityY:  // One of the sensitivity steps, up and down
            s_mod->set_setting(
                "mouse_sensitivity_y",
                controls::step_value(controls::kSensitivitySteps, s_set.look.sensitivity_y, v)
            );
            break;
        case kRowInvert:  // Off or on
            s_mod->set_setting("invert_y", v == 1);
            break;
        case kRowTilt:  // Stays or levels out
            s_mod->set_setting("camera_tilt", std::string(v == 0 ? "hold" : "return"));
            break;
        case kRowIcons:  // Off or on
            s_mod->set_setting("key_prompts", v == 1);
            break;
        case kRowPreset: {  // A preset by its place, after Custom when Custom shows
            // From the player's own keys (Custom, the first choice) a preset asks first.
            const bool custom = controls::preset_matching(s_set.binds, preset_setting_now) < 0;
            const int p = custom ? v - 1 : v;

            // Custom itself chosen: no preset to take.
            if (p < 0) {
                break;
            }

            // The player's own keys would be lost: ask first, and take the preset on yes.
            if (custom) {
                s_pending_preset = p;
                page.confirm(
                    std::string("Your keys as ")
                        + controls::kPresets[static_cast<std::size_t>(p)].name + "?",
                    kAskPreset
                );
                return;
            }

            apply_preset(p);
            break;
        }
        default:  // A button row: handled above
            break;
    }

    read_settings(*s_mod);
    show(page, main_content());
}

// The Aim and combat page's events: a choice stepped is its setting's new value at once.
void combat_event(const openrac::UiPage& page, const openrac::UiEvent& e) {
    // The page opening: fill it as the settings are now.
    if (e.is(OPENRAC_UI_SHOW)) {
        show(page, combat_content());
        return;
    }

    // Only a choice stepped changes a setting from here on.
    if (!e.is(OPENRAC_UI_CHANGE)) {
        return;
    }

    const int v = e.value();

    // Each row's choice sets its setting.
    switch (e.item()) {
        case kRowAimToggle:  // Hold or toggle
            s_mod->set_setting("aim_toggle", v == 1);
            break;
        case kRowAimSensitivity:  // One of the aim sensitivity steps
            s_mod->set_setting(
                "aim_sensitivity",
                controls::step_value(controls::kAimSensitivitySteps, s_aim_sensitivity, v)
            );
            break;
        case kRowVignette:  // Off or on
            s_mod->set_setting("aim_vignette", v == 1);
            break;
        case kRowStrafe:  // Off, while firing, or always
            s_mod->set_setting(
                "strafe_fire",
                std::string(
                    v == 2   ? "always"
                    : v == 1 ? "firing"
                             : "off"
                )
            );
            break;
        default:  // No other row
            break;
    }

    read_settings(*s_mod);
    show(page, combat_content());
}

// The keys' page: a row for each page of keys.
void keys_event(const openrac::UiPage& page, const openrac::UiEvent& e) {
    // The page opening: one row per group of keys; a row chosen opens that group's page.
    if (e.is(OPENRAC_UI_SHOW)) {
        openrac::UiContent c;

        c.title = "Change keys";

        // Each group's title as a button.
        for (const controls::KeyPage& k : controls::kKeyPages) {
            c.items.push_back(openrac::UiItem::button(k.title));
        }

        show(page, c);
    } else if (e.is(OPENRAC_UI_CHOOSE) && e.item() >= 0
               && e.item() < static_cast<int>(s_page_group.size())) {
        s_page_group[static_cast<std::size_t>(e.item())].open();
    }
}

// Each tick a key is being taken: once every key and button is up, the next one pressed is the
// action's only bind, taken from any other action of its group; Escape keeps the one it had.
void capture_step(const openrac::UiPage& page, int group) {
    const openrac_input& in = *s_mod->api().input();

    // Wait for every key and button to be up, so the press that chose the row is not taken.
    if (!s_capture_armed) {
        s_capture_armed = !controls::any_held(in);
        return;
    }

    // Escape keeps the key the action had.
    if (controls::escape_pressed(in)) {
        end_capture();
        show(page, group_content(group));
        return;
    }

    const int bind = controls::pressed_bind(in);

    // Nothing pressed yet: keep waiting.
    if (bind == OPENRAC_BIND_NONE) {
        return;
    }

    const int row = s_capture_row;

    const Action a =
        controls::kKeyPages[static_cast<std::size_t>(group)].actions[static_cast<std::size_t>(row)];
    kbm::Bindings binds = s_set.binds;

    // Write every action whose keys changed, the one taking it from others included.
    for (const Action changed : controls::give(binds, a, bind)) {
        write_binds(changed, binds.of(changed));
    }

    end_capture();
    read_settings(*s_mod);
    show(page, group_content(group));
    // The key may have moved the cursor (an arrow, the wheel): back to the row.
    page.set_cursor(row);
}

// A page of keys: choosing a row takes a key for its action (capture_step); while one is being
// taken, Triangle (Escape) keeps the one it had instead of going back.
void group_event(int group, const openrac::UiPage& page, const openrac::UiEvent& e) {
    const bool taking = s_capture_page == group;

    // Opening or closing the page stops taking a key; opening fills it.
    if (e.is(OPENRAC_UI_SHOW) || e.is(OPENRAC_UI_HIDE)) {
        end_capture();

        // Opening: fill it.
        if (e.is(OPENRAC_UI_SHOW)) {
            show(page, group_content(group));
        }
    } else if (e.is(OPENRAC_UI_BACK)) {
        // While a key is being taken, Triangle keeps the old key; else it goes back.
        if (taking) {
            end_capture();
            show(page, group_content(group));
        } else {
            page.back();
        }
    } else if (e.is(OPENRAC_UI_CHOOSE) && !taking && e.item() >= 0) {
        s_capture_page = group;
        s_capture_row = e.item();
        s_capture_armed = false;
        show(page, group_content(group));
    } else if (e.is(OPENRAC_UI_FRAME) && taking) {
        capture_step(page, group);
    }
}

// The pages, and the pause menu's row that opens them, where the port has them.
void add_controls_page(openrac::Mod& mod) {
    // A port without pause menu rows or settings writes has no page for it.
    if (!mod.has_pause_items() || !mod.has_settings_set()) {
        return;
    }

    // A port that refuses a page leaves the menu without one, and the port logs why.
    try {
        s_page_main = mod.ui_page([](const openrac::UiPage& page, const openrac::UiEvent& e) {
            main_event(page, e);
        });
        s_page_combat = mod.ui_page([](const openrac::UiPage& page, const openrac::UiEvent& e) {
            combat_event(page, e);
        });
        s_page_keys = mod.ui_page([](const openrac::UiPage& page, const openrac::UiEvent& e) {
            keys_event(page, e);
        });

        // One page for each group of keys, each handling its own Back.
        for (std::size_t g = 0; g < s_page_group.size(); ++g) {
            const int group = static_cast<int>(g);

            s_page_group[g] = mod.ui_page(
                [group](const openrac::UiPage& page, const openrac::UiEvent& e) {
                    group_event(group, page, e);
                },
                OPENRAC_UI_OWN_BACK
            );
        }

        mod.ui_pause_item("Keyb. and Mouse", s_page_main);
        // Its title from the start: the list's description of the row reads it.
        show(s_page_main, main_content());
    } catch (const openrac::Error& e) {
        mod.warn(std::string("no keyboard and mouse page in the pause menu: ") + e.what());
    }
}

// Loads the mod on Going Commando: finds the disc's row, resets the state and hooks the cameras,
// the pad, the overlay and the pause menu. Throws on another game, an old port or an unknown disc.
void load(openrac::Mod& mod) {
    // This build is for Going Commando alone.
    if (mod.game() != "rac2") {
        throw openrac::Error("this is Going Commando's keyboard and mouse");
    }

    // The keyboard and mouse need the port's input interface.
    if (!mod.has_input()) {
        throw openrac::Error("needs OpenRAC with mod interface 1.3 (the keyboard and mouse)");
    }

    s_mod = &mod;
    s_disc = nullptr;

    // Find this disc's row by its version name.
    for (const Disc& d : kDiscs) {
        // The row for this disc.
        if (mod.version() == d.version) {
            s_disc = &d;
        }
    }

    // An unknown disc has no addresses to read.
    if (s_disc == nullptr) {
        throw openrac::Error("no addresses for the " + std::string(mod.version()) + " disc");
    }

    read_settings(mod);
    s_pad = kbm::Virtual{};
    s_keys = kbm::KeyStick{};
    s_look.reset();
    s_ring.reset();
    s_latch = kbm::Latch{};
    s_pulses.clear();
    s_dirs.reset();
    s_ring_open = false;
    s_tick = kNoTick;
    s_capture.reset();
    s_painter.forget();
    s_text_count = 0;
    s_click_pending = false;
    s_click_held = false;
    s_grid.reset();
    s_ring_seek.reset();
    s_dragging = false;

    s_follow_dx = 0.0f;
    s_follow_dy = 0.0f;
    s_follow_tick = kNoTick;
    s_tick_yaw = 0.0f;
    s_follows = false;
    s_aim_dx = 0.0f;
    s_aim_dy = 0.0f;
    s_aligned_tick = kNoTick;
    s_aims = false;
    s_aligned_locks = {};
    s_gyro_on = false;
    s_mouse_counts = false;
    s_tilt = {};
    s_asked = 0;
    s_asked_tick = kNoTick;
    s_reset_ticks = 0;
    s_aiming = false;
    s_aim_blend = 0.0f;
    s_aim_on = false;
    s_dodge_tick = -1;
    s_seen_item = 0;
    s_previous_item = 0;
    s_equip = mod.function<std::int32_t (*)(std::int32_t)>(s_disc->equip);

    // No Item_Equip on this disc: everything else still works.
    if (s_equip == nullptr) {
        mod.warn(
            std::string("no ") + s_disc->equip + " on this disc: the weapon keys take nothing"
        );
    }

    mod.take_input(OPENRAC_INPUT_KEYBOARD | OPENRAC_INPUT_MOUSE);
    openrac_rac2_set_follow_mouse([](std::uint32_t camera, std::uint32_t turn, std::uint32_t tilt) {
        follow_mouse(camera, turn, tilt);
    });
    openrac_rac2_set_aligned_mouse(
        [](std::uint32_t camera, std::uint32_t state, const float up[3], int turn, int tilt) {
            aligned_mouse(camera, state, up, turn, tilt);
        }
    );
    openrac::frontend::set_mouse_turn(picture_turn);
    mod.on_overlay([](void*, const openrac_overlay* o) { draw_aim(o); });
    end_capture();
    s_pending_preset = -1;
    add_controls_page(mod);
    mod.on_settings([] { read_settings(*s_mod); });
    mod.on_pad([](int port, std::uint8_t* report, int size) { on_pad(port, report, size); });
    mod.info("keyboard and mouse on the " + std::string(mod.version()) + " disc");
}

}  // namespace

namespace openrac::keyboard_mouse {

void query(openrac_mod_info* info) {
    info->api_major = OPENRAC_MOD_API_MAJOR;
    info->api_minor = OPENRAC_MOD_API_MINOR;
    info->id = "keyboard-mouse";
    info->version = "2.3.0";
}

int load(const openrac_api* api, openrac_mod* mod) {
    const int result = openrac::detail::load_built_in(api, mod, "keyboard-mouse", ::load);

    // Loaded: the overlay's activity follows the aim's vignette.
    if (result == 0) {
        mods::set_builtin_overlay_activity(mod, aim_overlay_active);
    }

    return result;
}

}  // namespace openrac::keyboard_mouse
