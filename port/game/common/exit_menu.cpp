// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The port's Exit item (exit_menu.h): its texts, the main menu's question page and the close.

#include "exit_menu.h"

#include <cstdio>
#include <cstring>
#include <string>

#include <SDL3/SDL.h>

#include "common/log.h"
#include "options_menu.h"

namespace openrac::frontend::exit_menu {

namespace {

// The texts' ids: past the mods' pages' and their pause items' (0x7C00 and 0x7D00 on, mod_ui.cpp)
// and below the options page's (0x7E00 on, options_menu.cpp).
constexpr int kTextFirst = 0x7D80;
constexpr gaddr kTextBytes = 64;  // a text's room, its end byte included

// The page menu (rac1-decomp pause.c, include/structs/menu.h; mod_ui.cpp describes it): its state (1 while
// a page switch runs), the page shown and the page asked for.
constexpr gaddr kState = 0x00;
constexpr gaddr kCurrent = 0x04;
constexpr gaddr kNext = 0x08;
constexpr std::int32_t kSwitching = 1;

// A MenuPage: its back, focus, screens (the title in slot 2, the list in slot 3) and pending focus.
constexpr gaddr kBack = 0x38;
constexpr gaddr kFocus = 0x40;
constexpr gaddr kScreens = 0x44;
constexpr gaddr kPending = 0x80;
constexpr gaddr kTitleSlot = 2;
constexpr gaddr kListSlot = 3;

// A MenuScreen: enter, leave and its moby; a text list's flags, items, up and down, cursor and
// scroll; a label's text.
constexpr gaddr kEnter = 0x08;
constexpr gaddr kLeave = 0x0C;
constexpr gaddr kMoby = 0x14;
constexpr gaddr kListFlags = 0x30;
constexpr gaddr kListItems = 0x34;
constexpr gaddr kListUp = 0x38;
constexpr gaddr kListDown = 0x3C;
constexpr gaddr kListCursor = 0x40;
constexpr gaddr kListScroll = 0x44;
constexpr gaddr kLabelText = 0x34;
constexpr gaddr kHeight = 0x24;  // set each frame from the panel's frame on the screen

// What of the Options page and of the Language page's title and list the question page copies (as
// a mod's page, mod_ui.cpp). The Options page's seqs, because going back plays the page's own
// backwards: the Options page's land on the main menu's rows, the Language page's on the Options
// page's frames, which the main menu then kept.
constexpr gaddr kPageCopy = 0x88;
constexpr gaddr kWidgetCopy = 0x60;

// A text list item {label, action, argument, sublabel, timer}, and the action the game's list
// update (update_menu_entry_actions) has no case for.
constexpr gaddr kItemBytes = 12;
constexpr std::int16_t kIgnoredAction = 0x7F;

// The list's flags: rows as high as the font (0x10), centred (0x400), wrapping (0x1000), scrolled
// by whole rows (0x8000), as Planets'.
constexpr std::uint32_t kListLayout = 0x10u | 0x400u | 0x1000u | 0x8000u;

// The first pad's buttons pressed this tick (openrac_front_end.pad + 0x1C4) as the game's menus
// test them: Cross (update_menu_entry_actions' confirm).
constexpr gaddr kPadPressed = 0x1C4;
constexpr std::uint32_t kPadCross = 0x40;

// The menus' confirm sound (openrac_front_end.menu_sound).
constexpr int kConfirmSound = 0x11;

// The question's rows.
constexpr std::int32_t kYesRow = 0;
constexpr std::int32_t kNoRow = 1;

// Where draw_menu_text_list puts the two rows in the normal font (12) with font-high rows: the
// first's top at the row height (15) less half the font, each row a line (14) and 8 apart. The
// middle of the pair, from the list's top before its scroll.
constexpr std::int32_t kRowsMiddle = (15 - 12 / 2) + (14 + 8 + 14) / 2;

// NOLINTBEGIN(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast): GREF and G, guest.h's C macros, cast through void*

// Returns the 32-bit word of game memory at `at`.
gaddr word(gaddr at) {
    return GREF(std::uint32_t, at);
}

// NOLINTEND(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast)

// A Cross press on the question page. A press counts once Cross was let go while the page was
// ready, so the press that opened the page is not taken, nor one a later frame reads again.
class CrossPress {
public:
    // Returns true for a new press of Cross on the first pad. `ready`: the page is settled with
    // its list in hand; false forgets any release seen.
    bool take(const openrac_front_end& fe, bool ready) {
        // Not ready: a release seen before does not count for the page that comes next.
        if (!ready) {
            m_armed = false;
            return false;
        }

        // Let go: the next press is the player's.
        if ((word(fe.pad + kPadPressed) & kPadCross) == 0) {
            m_armed = true;
            return false;
        }

        const bool pressed = m_armed;

        m_armed = false;

        return pressed;
    }

private:
    // True once Cross was seen let go on a ready page, so the next press counts.
    bool m_armed = false;
};

// What the module made in game memory, and the main menu's question's Cross.
struct State {
    gaddr texts = 0;  // kTextCount texts of kTextBytes
    // The question page and its copied title and list, and the list's items; 0 until made.
    gaddr page = 0, title = 0, list = 0, items = 0;
    // Cross on the question page.
    CrossPress cross;
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the exit menu's free functions carry no state pointer (11.4)

// The module's state; only the game thread touches it.
State g_state;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Makes the texts' room in game memory, outside the game's text lookup (which then only fills it).
void prepare() {
    // Made once: the room stays the texts' for the whole run.
    if (g_state.texts == 0) {
        g_state.texts = openrac_guest_static(kTextBytes * kTextCount);
    }
}

// NOLINTBEGIN(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast): GREF and G, guest.h's C macros, cast through void*

// Writes at `at` a text list item labelled `label` with an action the game ignores (0x7F, drawn as
// any item): the port answers Cross on it.
void put_item(gaddr at, Text label) {
    // The item's fields: label (0), action (2), argument (4), sublabel (8), timer (10).
    GREF(std::int16_t, at) = static_cast<std::int16_t>(text_id(label));
    GREF(std::int16_t, at + 2) = kIgnoredAction;
    GREF(std::uint32_t, at + 4) = 0;
    GREF(std::int16_t, at + 8) = 0;
    GREF(std::int16_t, at + 10) = 0;
}

// NOLINTEND(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast)

// Plays the menus' confirm sound on the moby of text list `widget`.
void cue(const openrac_front_end& fe, gaddr widget) {
    // A front end without the menus' sounds stays silent.
    if (fe.menu_sound != nullptr) {
        fe.menu_sound(kConfirmSound, word(widget + kMoby));
    }
}

// The game closed, as the window's close button closes it: logged, the window's quit event sent
// (the frame loop ends the program normally).
void quit() {
    log::info("exit: chosen in the main menu, closing the game");
    SDL_Event event;

    SDL_zero(event);
    event.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&event);
}

}  // namespace

int text_id(Text text) {
    return kTextFirst + static_cast<int>(text);
}

// NOLINTBEGIN(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast): GREF and G, guest.h's C macros, cast through void*

std::uint32_t text(int id) {
    // Another module's id, or the game's.
    if (id < kTextFirst || id >= kTextFirst + kTextCount) {
        return 0;
    }

    prepare();
    const int index = id - kTextFirst;
    const gaddr at = g_state.texts + kTextBytes * static_cast<gaddr>(index);
    // Written at each lookup: the player may have changed the language since.
    const std::string shown = options_menu::game_text(kWords[index].text[options_menu::language()]);

    std::snprintf(static_cast<char*>(G(at)), kTextBytes, "%s", shown.c_str());

    return at;
}

gaddr title_page(const openrac_front_end& fe) {
    // Made once, in the boot program's memory, which stays loaded with the title.
    if (g_state.page != 0) {
        return g_state.page;
    }

    prepare();
    g_state.page = openrac_guest_static(kPageCopy);
    g_state.title = openrac_guest_static(kWidgetCopy);
    g_state.list = openrac_guest_static(kWidgetCopy);
    // Yes, No and a zeroed item after them, which ends the list (assumed).
    g_state.items = openrac_guest_static(kItemBytes * 3);
    std::memcpy(G(g_state.page), G(fe.options_page), kPageCopy);
    std::memcpy(G(g_state.title), G(fe.language_title), kWidgetCopy);
    std::memcpy(G(g_state.list), G(fe.language_list), kWidgetCopy);
    std::memset(G(g_state.items), 0, static_cast<std::size_t>(kItemBytes) * 3);
    put_item(g_state.items, kYes);
    put_item(g_state.items + kItemBytes, kNo);
    GREF(std::int32_t, g_state.title + kLabelText) = text_id(kAsk);
    // The list keeps the game's update (cursor, Triangle back) but not its enter, which would put
    // the cursor on the language's row.
    GREF(std::uint32_t, g_state.list + kListFlags) = kListLayout;
    GREF(std::uint32_t, g_state.list + kListItems) = g_state.items;
    GREF(std::uint32_t, g_state.list + kListUp) = 0;
    GREF(std::uint32_t, g_state.list + kListDown) = 0;
    GREF(std::int32_t, g_state.list + kListCursor) = kNoRow;
    GREF(std::int32_t, g_state.list + kListScroll) = 0;
    GREF(std::uint32_t, g_state.list + kEnter) = 0;
    GREF(std::uint32_t, g_state.list + kLeave) = 0;
    // The page's screens are 4-byte pointers, one per slot.
    GREF(std::uint32_t, g_state.page + kScreens + 4 * kTitleSlot) = g_state.title;
    GREF(std::uint32_t, g_state.page + kScreens + 4 * kListSlot) = g_state.list;
    GREF(std::uint32_t, g_state.page + kFocus) = g_state.list;
    GREF(std::uint32_t, g_state.page + kPending) = 0;
    GREF(std::uint32_t, g_state.page + kBack) = fe.main_page;

    return g_state.page;
}

void update_title(const openrac_front_end& fe) {
    // No Exit row in the main menu: nothing to answer.
    if (g_state.page == 0) {
        return;
    }

    const gaddr menu = fe.page_menu;

    // Another page: the question opens on No next time.
    if (word(menu + kCurrent) != g_state.page) {
        GREF(std::int32_t, g_state.list + kListCursor) = kNoRow;
        g_state.cross.take(fe, false);
        return;
    }

    // Yes and No in the middle of the panel, whose height the drawing set last frame.
    const std::int32_t height = GREF(std::int32_t, g_state.list + kHeight);

    // Before the first frame draws the panel its height is unknown; leave the scroll.
    if (height > 0) {
        GREF(std::int32_t, g_state.list + kListScroll) = kRowsMiddle - height / 2;
    }

    const bool ready = GREF(std::int32_t, menu + kState) != kSwitching
                       && word(g_state.page + kFocus) == g_state.list;

    // No new Cross on a settled page.
    if (!g_state.cross.take(fe, ready)) {
        return;
    }

    cue(fe, g_state.list);

    // Yes closes the game; No goes back to the main menu, as Triangle does.
    if (GREF(std::int32_t, g_state.list + kListCursor) == kYesRow) {
        quit();
    } else {
        GREF(std::uint32_t, menu + kNext) = fe.main_page;
    }
}

// NOLINTEND(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast)

}  // namespace openrac::frontend::exit_menu
