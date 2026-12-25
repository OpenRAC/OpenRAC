// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The developer level menu (debug_menu.h): the Planets page put into the game's own front end, the
// fallback selector the port draws, and the level start both of them ask for.

#include "debug_menu.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <string>

#include "common/env.h"
#include "common/log.h"
#include "frontend.h"
#include "frontend/shortcuts.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "options_menu.h"
#include "polaris/features/ui/canvas.h"
#include "polaris/features/ui/picture_blit.h"

namespace openrac::frontend::debug_menu {

namespace {

constexpr int kVisibleLevels = 19;  // rows on screen; the catalog may contain more

// The game's front end as its program describes it (game_host.h, openrac_front_end): its levels
// and how to start one, and its page menu. Null for a game without one.
const openrac_front_end* front_end() {
    const openrac_front_end* fe = openrac_game_front_end;

    // A front end with no levels or no way to start one is no use to the menu.
    return fe != nullptr && fe->levels > 0 && fe->start_level != nullptr ? fe : nullptr;
}

// Returns the number of levels the front end lists.
int level_count() {
    const openrac_front_end* fe = front_end();

    // Without a front end the count is 1, so the cursor's wrap never divides by zero.
    return fe != nullptr ? fe->levels : 1;
}

// The launcher's developer mode (OPENRAC_DEVELOPER=1): without it the menus are the game's own.
bool developer() {
    return env::flag(env::Var::Developer);
}

// Open only over the boot program (title and main menu), where a new game can be started, unless
// the game can start a level from inside one.
bool available(int loaded_overlay) {
    return developer() && front_end() != nullptr
           && (loaded_overlay == OPENRAC_OVERLAY_EXE || front_end()->start_level_anywhere != 0);
}

// The menu's state between frames.
struct State {
    // Whether the port's selector is shown, and the row its cursor is on.
    bool open = false;
    int cursor = 0;
    int start = -1;       // a level to start at the next update
    bool native = false;  // asked for from the game's Options page (with its sound)
    // A level was started and the game has not left the boot program yet: the Planets page stays
    // on screen for a few frames while the flight loads, and a press on it then (a second Cross
    // or Space) reached the game's menu and left a black screen instead of the level.
    bool launched = false;
    std::uint16_t previous = 0xFFFF;  // pad 0 as last seen (active low)
    renderer::ui::PictureBlit blit;   // Draws the menu's picture over the frame.
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the menu's free functions carry no state pointer (11.4)

// The one menu. The game's thread reads and writes it (assumed: event, update, pad and draw run
// there).
State g_menu;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// What --level N with OPENRAC_DIRECT does (rac1: port/game/rac1/host/boot.c, rac1_start_level).
void start_level(int level) {
    front_end()->start_level(level);
    log::info("debug menu: starting level {}", level);
}

// ---- Rac1: a "Planets" entry in the front end's Options list, opening a page of levels ----
//
// The front end's pages are data in the boot program (docs of ReRAC's menus.md section 3: a page is
// seq[14], parent, kind, focus, widget[14]; a list widget has its flags at +0x30, items at +0x34
// and cursor at +0x40; an item is {label, action, arg, sublabel, timer}). The Options list's enter
// (0x28dbb8 in ReRAC's level 1) puts the PAL list (Language, Video, Sound) in the widget each time,
// so its items pointer is pointed at a copy with a fourth entry whenever it shows the original.
// The entry opens (action 3) a copy of the Language page whose title and list are the game's own
// widgets with other data: the title "Planets" (text 20216) and one item per level, labelled with
// the game's planet names, drawn by the game's scroll list (func_0021E4B0) in the game's font. An
// item's action is one the list ignores (0x7F); Cross on it is taken here, with the game's confirm
// sound, and starts the level as start_level does. The addresses are the disc's own
// (openrac_front_end, from the game's program).
namespace page {

// An item action the game's list does nothing for, so Cross on a level is left to this file
// (assumed).
constexpr std::int16_t kIgnoredAction = 0x7F;
constexpr int kMaxItems = 8;  // the game's own Options items, at most (PAL: Language, Video, Sound)

// The guest memory of the Planets page, made once (all 0 until build runs).
struct Native {
    gaddr base = 0;           // the items the Options list had (the game's, or options_menu's)
    gaddr options_items = 0;  // those, then Planets
    // The page, its title and list widgets, and the level items.
    gaddr page = 0, title = 0, list = 0, items = 0;
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the Planets page's free functions carry no state pointer (11.4)

// The one Planets page. Only the game's thread touches it (assumed, as `g_menu`).
Native g_page;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// NOLINTBEGIN(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast): GREF and G, guest.h's C macros, cast through void*

// Writes a 12-byte list item at `at`: label at +0, action at +2, arg at +4, sublabel and timer at
// +8 and +10, cleared (documented: the layout above).
void put_item(gaddr at, std::int16_t label, std::int16_t action, std::int32_t arg) {
    GREF(std::int16_t, at) = label;
    GREF(std::int16_t, at + 2) = action;
    GREF(std::int32_t, at + 4) = arg;
    GREF(std::int16_t, at + 8) = 0;
    GREF(std::int16_t, at + 10) = 0;
}

// Makes the Planets page in guest memory from the game's Language page.
void build() {
    // The page is made once and kept for the run.
    if (g_page.page != 0) {
        return;
    }

    const openrac_front_end& fe = *front_end();

    // A game whose pages are not described: the menu the port draws is the only one.
    if (fe.language_page == 0) {
        return;
    }

    // A page is 0xA0 bytes and a widget 0x60 (assumed). The items end with an empty one.
    g_page.page = openrac_guest_static(0xA0);
    g_page.title = openrac_guest_static(0x60);
    g_page.list = openrac_guest_static(0x60);
    g_page.items = openrac_guest_static(12 * static_cast<gaddr>(level_count() + 1));

    // One item per level, labelled with the game's planet name.
    for (int i = 0; i < level_count(); ++i) {
        put_item(g_page.items + 12 * static_cast<gaddr>(i), fe.planet_texts[i], kIgnoredAction, i);
    }

    // The page, title and list: the Language page's, with this data.
    std::memcpy(G(g_page.page), G(fe.language_page), 0xA0);
    std::memcpy(G(g_page.title), G(fe.language_title), 0x60);
    std::memcpy(G(g_page.list), G(fe.language_list), 0x60);
    // The title widget's text is at +0x34 (assumed).
    GREF(std::int32_t, g_page.title + 0x34) = fe.planets_text;
    // A scrolled list (0x8000: by whole rows), its items centred (0x400), wrapping (0x1000), rows
    // as high as the font (0x10); no language marker.
    GREF(std::uint32_t, g_page.list + 0x30) = 0x10u | 0x400u | 0x1000u | 0x8000u;
    // The list's items at +0x34 and its cursor at +0x40 (documented); the other fields cleared
    // (assumed). The page's focus is at +0x40 and its widget slots from +0x44 (documented).
    GREF(std::uint32_t, g_page.list + 0x34) = g_page.items;
    GREF(std::uint32_t, g_page.list + 0x38) = 0;
    GREF(std::uint32_t, g_page.list + 0x3C) = 0;
    GREF(std::int32_t, g_page.list + 0x40) = 0;
    GREF(std::int32_t, g_page.list + 0x44) = 0;
    GREF(std::uint32_t, g_page.page + 0x44 + 4 * 2) = g_page.title;
    GREF(std::uint32_t, g_page.page + 0x44 + 4 * 3) = g_page.list;
    GREF(std::uint32_t, g_page.page + 0x40) = g_page.list;  // focus
    GREF(std::uint32_t, g_page.page + 0x80) = 0;
}

// The Options list's items `base` (up to the one without a label), then Planets.
void list_planets(gaddr base) {
    // The copy for this list is already made.
    if (g_page.base == base) {
        return;
    }

    int count = 0;

    // Items are 12 bytes; the first with no label ends the list.
    while (count < kMaxItems && GREF(std::int16_t, base + 12 * static_cast<gaddr>(count)) != 0) {
        ++count;
    }

    const gaddr own = 12 * static_cast<gaddr>(count);

    g_page.base = base;
    // Room for the game's items, Planets and an empty item that ends the list.
    g_page.options_items = openrac_guest_static(own + 12 * 2);
    std::memcpy(G(g_page.options_items), G(base), own);
    // Action 3 opens the page `arg` points at (documented: the layout above).
    put_item(
        g_page.options_items + own,
        front_end()->planets_text,
        3,
        static_cast<std::int32_t>(g_page.page)
    );
}

// Once a frame over the front end: the Options list shows the entry.
void patch() {
    build();

    // A game whose pages are not described has no Planets page.
    if (g_page.page == 0) {
        return;
    }

    const openrac_front_end& fe = *front_end();
    // The items the Options list shows now, at +0x34 of the widget (documented).
    const gaddr shown = GREF(std::uint32_t, fe.options_list + 0x34);

    // The list's enter puts the original items back each time, so they are swapped again.
    if (shown == fe.options_items || (shown != 0 && shown == options_menu::options_items())) {
        list_planets(shown);
        GREF(std::uint32_t, fe.options_list + 0x34) = g_page.options_items;
    }
}

// Returns whether the game's menu shows the Planets page now; the current page is at +4 of the
// page menu (assumed).
bool on_page() {
    return g_page.page != 0 && front_end() != nullptr
           && GREF(std::uint32_t, front_end()->page_menu + 4) == g_page.page;
}

// Returns the level the Planets list's cursor is on.
int cursor() {
    const int c = GREF(std::int32_t, g_page.list + 0x40);

    // A cursor outside the levels counts as the first.
    return c >= 0 && c < level_count() ? c : 0;
}

// Plays the game's confirm sound, as its menus do on Cross.
void confirm_sound() {
    // A game with no menu sound described plays none. Sound 0x11 and the list's word at +0x14 are
    // what the game passes for a confirm (assumed).
    if (front_end()->menu_sound != nullptr) {
        front_end()->menu_sound(0x11, GREF(std::uint32_t, g_page.list + 0x14));
    }
}

// NOLINTEND(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast)

}  // namespace page

// Moves the selector's cursor `by` rows, wrapping at either end.
void move(int by) {
    g_menu.cursor = (g_menu.cursor + by + level_count()) % level_count();
}

// ---- Drawing: a picture made on the CPU in the chip's pixels, blitted over the frame ----

using renderer::ui::rgba;

// The game's menu colours (its panels' navy, khaki frame, light blue and yellow text).
constexpr std::uint32_t kNavy = rgba(14, 14, 30);
constexpr std::uint32_t kFrame = rgba(150, 146, 104);
constexpr std::uint32_t kText = rgba(136, 168, 255);
constexpr std::uint32_t kSelected = rgba(255, 255, 64);
constexpr std::uint32_t kTitle = rgba(230, 230, 230);
constexpr std::uint32_t kHint = rgba(120, 120, 140);

// The panel's layout in the chip's pixels: rows of 10, a title band of 30 and a hint band of 18.
constexpr int kRow = 10;
constexpr int kPanelWidth = 232;
constexpr int kPanelHeight = 30 + kVisibleLevels * kRow + 18;

// Draws the selector's panel: the title, the page of levels the cursor is on, and the keys.
renderer::ui::Canvas make_picture(const openrac_front_end& fe) {
    renderer::ui::Canvas p(kPanelWidth, kPanelHeight, kFrame);

    // A 2-pixel frame, the title and a rule under it; the numbers are pixel places on the panel.
    p.fill(2, 2, p.width() - 4, p.height() - 4, kNavy);
    p.draw_text(10, 9, "OPENRAC DEBUG: START A LEVEL", kTitle);
    p.fill(8, 20, p.width() - 16, 1, kFrame);
    // The list shows the whole page of rows that holds the cursor.
    const int first = (g_menu.cursor / kVisibleLevels) * kVisibleLevels;
    const int end = std::min(first + kVisibleLevels, level_count());

    // Rows start 27 pixels down, under the title's rule.
    for (int i = first; i < end; ++i) {
        const int y = 27 + (i - first) * kRow;
        const bool sel = i == g_menu.cursor;

        // The cursor's row gets a lighter band and a marker.
        if (sel) {
            p.fill(6, y - 2, p.width() - 12, 11, rgba(36, 36, 70));
            p.draw_text(10, y, ">", kSelected);
        }

        // One-digit numbers are padded so the names line up; a level with no name shows a dash.
        const std::string number = (i < 10 ? " " : "") + std::to_string(i);
        const char* name = fe.level_names[i] != nullptr ? fe.level_names[i] : "-";

        // The cursor's row is in the selected colour.
        p.draw_text(20, y, number + "  " + name, sel ? kSelected : kText);
    }
#if defined(__ANDROID__)
    p.draw_text(10, p.height() - 12, "X START   TRIANGLE CLOSE", kHint);  // no keyboard to name
#else
    p.draw_text(
        10,
        p.height() - 12,
        "X/RETURN START   TRIANGLE/" + shortcuts::label(shortcuts::Id::LevelSelect) + " CLOSE",
        kHint
    );
#endif

    return p;
}

// The pad's button bits, active low (assumed).
constexpr std::uint16_t kPadSelect = 0x0001;
constexpr std::uint16_t kPadUp = 0x0010;
constexpr std::uint16_t kPadDown = 0x0040;
constexpr std::uint16_t kPadCross = 0x4000;
constexpr std::uint16_t kPadTriangle = 0x1000;

// Hides the pad from the game's menu while a level started from the selector loads.
void hold_while_launching(std::uint16_t& buttons) {
    // The game's menu must not act on presses while the level starts (a Cross there broke the
    // start on both discs); once the menu is gone the presses are the game's again, so Start still
    // skips the flight. All bits set: no button pressed.
    if (page::on_page()) {
        buttons = 0xFFFF;
    }
}

// Starts the level under the Planets page's cursor, on Cross; the game's list ignores the item's
// action, and Cross is hidden from it.
void start_from_page(std::uint16_t& buttons) {
    g_menu.start = page::cursor();
    g_menu.native = true;
    buttons = static_cast<std::uint16_t>(buttons | kPadCross);
}

// Opens the closed selector on Select over the boot program; the game sees no buttons that frame.
void open_on_select(std::uint16_t& buttons, std::uint16_t pressed, int loaded_overlay) {
    // Select opens it, only over the boot program.
    if ((pressed & kPadSelect) != 0 && available(loaded_overlay)
        && loaded_overlay == OPENRAC_OVERLAY_EXE) {
        g_menu.open = true;
        buttons = 0xFFFF;
    }
}

// Moves, closes or starts from the open selector by the buttons `pressed` this frame.
void steer_selector(std::uint16_t pressed) {
    // Up and Down move the cursor one row, as the arrow keys do.
    if ((pressed & kPadUp) != 0) {
        move(-1);
    }

    // Down, a row further.
    if ((pressed & kPadDown) != 0) {
        move(1);
    }

    // Triangle or Select closes the selector.
    if ((pressed & (kPadTriangle | kPadSelect)) != 0) {
        g_menu.open = false;
    }

    // Cross starts the level under the cursor.
    if ((pressed & kPadCross) != 0) {
        g_menu.start = g_menu.cursor;
        g_menu.open = false;
    }
}

}  // namespace

bool is_open() {
    return g_menu.open;
}

bool event(const SDL_Event& e, int loaded_overlay) {
    // Only fresh key presses work the menu; a held key's repeats do not.
    if (e.type != SDL_EVENT_KEY_DOWN || e.key.repeat) {
        return false;
    }

    const SDL_Keycode key = e.key.key;

    // Closed, the menu takes only its own key, and not while a level it started loads.
    if (!g_menu.open) {
        // The key opens it only where a level can be started.
        if (shortcuts::hit(shortcuts::Id::LevelSelect, e.key) && available(loaded_overlay)
            && !g_menu.launched) {
            g_menu.open = true;
            return true;
        }

        return false;
    }

    // The same key closes it.
    if (shortcuts::hit(shortcuts::Id::LevelSelect, e.key)) {
        g_menu.open = false;
        return true;
    }

    // The menu's keys: close, move by one or by five, start the level under the cursor.
    switch (key) {
        case SDLK_BACKSPACE:
            g_menu.open = false;
            return true;
        case SDLK_UP:
            move(-1);
            return true;
        case SDLK_DOWN:
            move(1);
            return true;
        case SDLK_PAGEUP:
            move(-5);
            return true;
        case SDLK_PAGEDOWN:
            move(5);
            return true;
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
        case SDLK_SPACE:
            g_menu.start = g_menu.cursor;
            g_menu.open = false;
            return true;
        default:
            // The game's keys stay with the menu while it is open.
            return true;
    }
}

void filter_pad(std::uint16_t& buttons, int loaded_overlay) {
    const std::uint16_t pressed =
        static_cast<std::uint16_t>(~buttons & g_menu.previous);  // newly down

    g_menu.previous = buttons;

    // A level was started from the menu and is still loading.
    if (g_menu.launched) {
        hold_while_launching(buttons);
        return;
    }

    // Cross on the game's own Planets page.
    if (!g_menu.open && available(loaded_overlay) && page::on_page()
        && (pressed & kPadCross) != 0) {
        start_from_page(buttons);
        return;
    }

    // Closed, the selector takes only Select, and only over the boot program.
    if (!g_menu.open) {
        open_on_select(buttons, pressed, loaded_overlay);
        return;
    }

    // The game left the front end, so the selector closes.
    if (!available(loaded_overlay)) {
        g_menu.open = false;
        return;
    }

    steer_selector(pressed);
    buttons = 0xFFFF;
}

void update(int loaded_overlay, std::uint64_t frame) {
    // Unset, the menu is never opened by script.
    static const std::int64_t open_at = env::integer(env::Var::DebugMenu, -1);
    static bool opened_by_script = false;
    // The program a level was started from: its leaving ends the launch.
    static int launched_from = OPENRAC_OVERLAY_EXE;

    // OPENRAC_DEBUG_MENU opens the menu once, at its frame, once a level can be started.
    if (!opened_by_script && open_at >= 0 && frame >= static_cast<std::uint64_t>(open_at)
        && available(loaded_overlay)) {
        opened_by_script = true;
        g_menu.open = true;
    }

    // The game left the front end, so the selector closes.
    if (g_menu.open && !available(loaded_overlay)) {
        g_menu.open = false;
    }

    const bool over_front_end = available(loaded_overlay);

    // The program the level was started from has gone: the launch is over.
    if (loaded_overlay != launched_from) {
        g_menu.launched = false;
    }

    // The Planets entry goes into the Options list only over the boot program.
    if (over_front_end && loaded_overlay == OPENRAC_OVERLAY_EXE) {
        page::patch();
    }

    // Nothing to start, or a start is under way: a request now is dropped.
    if (g_menu.start < 0 || g_menu.launched) {
        g_menu.start = -1;
        g_menu.native = false;
        return;
    }

    const int level = g_menu.start;
    const bool native = g_menu.native;

    g_menu.start = -1;
    g_menu.native = false;

    // The game may have left the front end since the request; then nothing starts.
    if (over_front_end) {
        // The game's page plays its own confirm sound; the port's selector has none.
        if (native) {
            page::confirm_sound();
        }

        start_level(level);
        g_menu.launched = true;
        launched_from = loaded_overlay;
    }
}

void draw(unsigned framebuffer, int width, int height) {
    // A closed menu or an empty frame has nothing to draw.
    if (!g_menu.open || width <= 0 || height <= 0) {
        return;
    }

    // The menu is only open in a game with a front end (available()).
    const renderer::ui::Canvas p = make_picture(*front_end());
    // The picture in the chip's pixels: the frame is the game's 512 x 448 scaled.
    const float sx = static_cast<float>(width) / 512.0f;
    const float sy = static_cast<float>(height) / 448.0f;
    const int w = static_cast<int>(static_cast<float>(p.width()) * sx);
    const int h = static_cast<int>(static_cast<float>(p.height()) * sy);
    const renderer::ui::PictureRect centred{(width - w) / 2, (height - h) / 2, w, h};

    // run_graphics runs the blit to completion on the graphics owner before it returns.
    run_graphics([&] {
        g_menu.blit.draw(framebuffer, {p.pixels(), p.width(), p.height()}, centred);
    });
}

void release() {
    g_menu.blit.release();
}

}  // namespace openrac::frontend::debug_menu
