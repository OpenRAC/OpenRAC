// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "mod_menu_rows.h"

#include <algorithm>
#include <array>
#include <utility>

#include "mod_api/internal.h"
#include "mod_play.h"

namespace openrac::mods::menu_rows {

namespace {

// The menus of openrac_mod.h, one bit each.
constexpr std::uint32_t kMenus = OPENRAC_MENU_PAGES | OPENRAC_MENU_SAVE_MARKS;

// The ticks a menu's rows stay after it was last drawn: a game may draw at the tick's either end.
constexpr int kTicksKept = 2;

// The shape of the game's own picture, and its middle in the overlay's units across.
constexpr float kGameAspect = 4.0f / 3.0f;
constexpr float kMiddle = 256.0f;

// One menu: what it shows, and who draws it.
struct Menu {
    std::uint32_t bit;                   // its OPENRAC_MENU_* bit
    const openrac_mod* owner = nullptr;  // the mod that draws its rows
    int ticks_left = 0;                  // 0: it is not on the screen
    Shown shown = {};                    // what it showed last
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the menus' free functions carry no state pointer (11.4)

// Both menus. The game's thread only.
std::array<Menu, 2> g_menu_rows{{{OPENRAC_MENU_PAGES}, {OPENRAC_MENU_SAVE_MARKS}}};
// The game's 4:3 picture's part of the shown one across: 1 on a 4:3 picture. The game's thread only.
float g_across = 1.0f;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// The menu of bit `menu`, or null for no single menu's.
Menu* find(std::uint32_t menu) {
    auto* const it = std::find_if(g_menu_rows.begin(), g_menu_rows.end(), [&](const Menu& m) {
        return m.bit == menu;
    });

    return it != g_menu_rows.end() ? it : nullptr;
}

}  // namespace

bool publish(std::uint32_t menu, Shown shown) {
    Menu* const m = find(menu);

    // Only the menus the interface names have rows.
    if (m == nullptr) {
        return false;
    }

    m->shown = std::move(shown);
    m->ticks_left = kTicksKept;

    return taken(menu);
}

bool taken(std::uint32_t menu) {
    const Menu* const m = find(menu);

    // Most of the time no mod draws it.
    if (m == nullptr || m->owner == nullptr) {
        return false;
    }

    // A mod whose overlay is not drawn now would leave the player without rows.
    const std::uint32_t phase = overlay_phase_now();

    return std::any_of(
        detail::g_overlays.begin(),
        detail::g_overlays.end(),
        [&](const detail::OverlayCallback& c) { return c.mod == m->owner && c.wanted(phase); }
    );
}

const Shown* shown(std::uint32_t menu) {
    const Menu* const m = find(menu);

    return m != nullptr && m->ticks_left > 0 ? &m->shown : nullptr;
}

int take(const openrac_mod* mod, std::uint32_t menus) {
    // A bit of a later interface.
    if ((menus & ~kMenus) != 0) {
        return OPENRAC_E_UNKNOWN;
    }

    // All of them or none.
    for (const Menu& m : g_menu_rows) {
        // One mod a menu.
        if ((menus & m.bit) != 0 && m.owner != nullptr && m.owner != mod) {
            return OPENRAC_E_TAKEN;
        }
    }

    // Those asked for are the mod's, and its others go back.
    for (Menu& m : g_menu_rows) {
        // Another mod's stays its own.
        if ((menus & m.bit) != 0) {
            m.owner = mod;
        } else if (m.owner == mod) {
            // Not asked for any more.
            m.owner = nullptr;
        }
    }

    return OPENRAC_OK;
}

void drop(const openrac_mod* mod) {
    // OpenRAC draws again what the mod drew.
    for (Menu& m : g_menu_rows) {
        // Another mod's stays its own.
        if (m.owner == mod) {
            m.owner = nullptr;
        }
    }
}

void set_aspect(float aspect) {
    // The picture is never narrower than the game's; an unknown shape (0) is the game's.
    g_across = aspect > kGameAspect ? kGameAspect / aspect : 1.0f;
}

float fit_x(float x) {
    return kMiddle + (x - kMiddle) * g_across;
}

float fit_width(float width) {
    return width * g_across;
}

void tick() {
    // Each menu's time on the screen without being drawn again.
    for (Menu& m : g_menu_rows) {
        m.ticks_left = std::max(m.ticks_left - 1, 0);
    }
}

void reset() {
    // No mod draws, and nothing is on the screen.
    for (Menu& m : g_menu_rows) {
        m = Menu{m.bit};
    }

    g_across = 1.0f;
}

}  // namespace openrac::mods::menu_rows
