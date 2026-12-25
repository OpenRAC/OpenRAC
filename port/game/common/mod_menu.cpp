// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mods' menu entries of mod_menu.h: each entry's copy of the Language page in game memory, the
// Options list with the entries' items after the given ones, the pad while a page is open, and the
// page's picture, kept for the window's draw.

#include "mod_menu.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "common/log.h"
#include "mods.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/openrac_mod.h"
#include "polaris/features/ui/canvas.h"
#include "polaris/features/ui/picture_blit.h"

namespace openrac::frontend::mod_menu {

namespace {

// The entries' text ids: past the game's (under 0x7000) and the options page's (0x7E00 on).
constexpr int kTextFirst = 0x7F00;
// A label's room in game memory, its end included (menu_entry keeps 31 characters).
constexpr gaddr kTextBytes = 32;
// An Options list item: label, action, page, sublabel, timer.
constexpr gaddr kItemBytes = 12;
// The Options list's items before the mods' entries, at most (Language, Video, Sound, Planets).
constexpr int kMaxItems = 8;
// The game's list actions: open the page in the item's word; one the list ignores.
constexpr std::int16_t kOpenPage = 3;
constexpr std::int16_t kIgnoredAction = 0x7F;
// What is copied of the Language page, its title and its list (debug_menu.cpp's sizes).
constexpr gaddr kPageBytes = 0xA0;
constexpr gaddr kWidgetBytes = 0x60;
// A page's focus and widgets; a list's flags, items and cursor; a title's text (debug_menu.cpp).
constexpr gaddr kPageFocus = 0x40;
constexpr gaddr kPageWidgets = 0x44;
constexpr gaddr kListFlags = 0x30;
constexpr gaddr kListItems = 0x34;
constexpr gaddr kListCursor = 0x40;
constexpr gaddr kTitleText = 0x34;
// The list's flags: rows as high as the font (0x10), centred (0x400).
constexpr std::uint32_t kListRows = 0x10u | 0x400u;
// Pad 0's Triangle, active low, and how many ticks a press the game missed waits to be tried again.
constexpr std::uint16_t kTriangle = 0x1000;
constexpr int kRetryTicks = 60;
// The page's colour where the mod draws nothing.
constexpr std::uint32_t kBlank = renderer::ui::rgba(0, 0, 0);

// One entry's copy of the Language page, and its label in game memory.
struct Page {
    // The entry's page, title and list widgets, the list's item and its label, all in game memory.
    gaddr page = 0, title = 0, list = 0, item = 0, label = 0;
};

// The module's state. update and filter_pad run on the game's thread (assumed); the window's draw
// reads only `shown`, under `shown_lock`, and uses `blit`.
struct State {
    // The entries' pages, made in order and kept for the session.
    std::array<Page, OPENRAC_MENU_ENTRIES_MAX> pages{};
    int made = 0;                     // how many of pages are made
    gaddr items = 0;                  // the Options list's items with the entries after them
    gaddr items_for = 0;              // the items those were made from
    int open = -1;                    // the entry whose page is shown, or -1
    bool opened = false;              // the open page's callback has not run yet
    bool closing = false;             // the mod closed its page: Triangle is pressed for the game
    int press_in = 0;                 // ticks until Triangle is pressed (again)
    bool pressing = false;            // Triangle is held for the game this tick
    std::uint16_t previous = 0xFFFF;  // pad 0 as last seen (active low)
    std::uint32_t held = 0;           // the OPENRAC_PAD_* buttons down now
    std::uint32_t pressed = 0;        // those that went down since the callback last ran
    // The picture the open page's callback draws on.
    renderer::ui::Canvas canvas{OPENRAC_MENU_WIDTH, OPENRAC_MENU_HEIGHT, kBlank};
    // The last page drawn, for the window's draw (which may run on another thread).
    std::mutex shown_lock;
    std::vector<std::uint8_t> shown;
    // Draws `shown` over the frame; a GPU object of the window's context.
    renderer::ui::PictureBlit blit;
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the menu entries' free functions carry no state pointer (11.4)

// The one state of the module; see State for which thread touches what.
State g_state;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// The game's front end when it has the Language page the entries' pages are copied from.
const openrac_front_end* front_end() {
    const openrac_front_end* fe = openrac_game_front_end;

    return fe != nullptr && fe->language_page != 0 && fe->options_list != 0 ? fe : nullptr;
}

// NOLINTBEGIN(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast): GREF and G, guest.h's C macros, cast through void*

// An entry's label as the game's text: ASCII, anything else a question mark.
void put_label(gaddr at, const std::string& label) {
    std::string ascii = label;

    std::replace_if(ascii.begin(), ascii.end(), [](char c) { return c < ' ' || c > '~'; }, '?');
    std::snprintf(static_cast<char*>(G(at)), kTextBytes, "%s", ascii.c_str());
}

// Writes an Options list item at `at`: the label's text id, the action and its word, then a
// sublabel and a timer of 0 (debug_menu.cpp's layout of a 12-byte item).
void put_item(gaddr at, std::int16_t label, std::int16_t action, std::uint32_t arg) {
    GREF(std::int16_t, at) = label;
    GREF(std::int16_t, at + 2) = action;
    GREF(std::uint32_t, at + 4) = arg;
    GREF(std::int16_t, at + 8) = 0;
    GREF(std::int16_t, at + 10) = 0;
}

// Makes the pages of the entries not made yet: the Language page, title and list copied, the title
// the entry's label, the list one item the list ignores.
void build(const openrac_front_end& fe) {
    const int count = std::min(mods::menu_entry_count(), OPENRAC_MENU_ENTRIES_MAX);

    // Entries a mod added since the last tick get their pages; the ones made stay.
    for (; g_state.made < count; ++g_state.made) {
        Page& p = g_state.pages[static_cast<std::size_t>(g_state.made)];
        const auto id = static_cast<std::int16_t>(kTextFirst + g_state.made);

        p.page = openrac_guest_static(kPageBytes);
        p.title = openrac_guest_static(kWidgetBytes);
        p.list = openrac_guest_static(kWidgetBytes);
        p.item = openrac_guest_static(kItemBytes * 2);
        p.label = openrac_guest_static(kTextBytes);
        put_label(p.label, mods::menu_entry_label(g_state.made));
        std::memcpy(G(p.page), G(fe.language_page), kPageBytes);
        std::memcpy(G(p.title), G(fe.language_title), kWidgetBytes);
        std::memcpy(G(p.list), G(fe.language_list), kWidgetBytes);
        std::memset(G(p.item), 0, std::size_t{kItemBytes} * 2);
        put_item(p.item, id, kIgnoredAction, 0);
        GREF(std::int32_t, p.title + kTitleText) = id;
        GREF(std::uint32_t, p.list + kListFlags) = kListRows;
        GREF(std::uint32_t, p.list + kListItems) = p.item;

        // No list above or below, the cursor on the item, as debug_menu.cpp's Planets list.
        for (gaddr at = kListItems + 4; at <= kListCursor + 4; at += 4) {
            GREF(std::uint32_t, p.list + at) = 0;
        }

        // The title and the list fill the page's third and fourth widget slots (debug_menu.cpp).
        GREF(std::uint32_t, p.page + kPageWidgets + 4 * 2) = p.title;
        GREF(std::uint32_t, p.page + kPageWidgets + 4 * 3) = p.list;
        GREF(std::uint32_t, p.page + kPageFocus) = p.list;
    }
}

// Whether the items at `items` already open the first entry's page.
bool lists_entries(gaddr items) {
    // The list holds the game's items and the entries at most; past that it cannot be a mod'g_state.
    for (int i = 0; i < kMaxItems + OPENRAC_MENU_ENTRIES_MAX; ++i) {
        const gaddr at = items + kItemBytes * static_cast<gaddr>(i);

        // The list ends at an item without a label.
        if (GREF(std::int16_t, at) == 0) {
            return false;
        }

        // The item that opens the first entry's page is a mod'g_state.
        if (GREF(std::int16_t, at + 2) == kOpenPage
            && GREF(std::uint32_t, at + 4) == g_state.pages[0].page) {
            return true;
        }
    }

    return false;
}

// The Options list shows the entries after whatever items it was given (the game's, or the port's
// with Video and Planets): a copy of those with the mods' entries after them, made again when they
// change.
void list_entries(const openrac_front_end& fe) {
    const gaddr shown = GREF(std::uint32_t, fe.options_list + kListItems);

    // A list given nothing, or the port's copy, needs nothing.
    if (shown == 0 || shown == g_state.items || lists_entries(shown)) {
        return;
    }

    // A new list from the game is copied once; the same list keeps the copy made from it.
    if (g_state.items_for != shown) {
        int count = 0;

        // Counts the given items up to the first without a label, at most kMaxItems.
        while (count < kMaxItems
               && GREF(std::int16_t, shown + kItemBytes * static_cast<gaddr>(count)) != 0) {
            ++count;
        }

        const gaddr own = kItemBytes * static_cast<gaddr>(count);

        g_state.items_for = shown;
        g_state.items =
            openrac_guest_static(own + kItemBytes * static_cast<gaddr>(g_state.made + 1));
        std::memcpy(G(g_state.items), G(shown), own);

        // Each made entry gets an item that opens its page.
        for (int i = 0; i < g_state.made; ++i) {
            const Page& p = g_state.pages[static_cast<std::size_t>(i)];

            put_item(
                g_state.items + own + kItemBytes * static_cast<gaddr>(i),
                static_cast<std::int16_t>(kTextFirst + i),
                kOpenPage,
                p.page
            );
        }

        // An item without a label ends the list.
        std::memset(
            G(g_state.items + own + kItemBytes * static_cast<gaddr>(g_state.made)), 0, kItemBytes
        );
    }

    GREF(std::uint32_t, fe.options_list + kListItems) = g_state.items;
}

// The entry whose page the game shows now, or -1.
int shown_entry(const openrac_front_end& fe) {
    // The page menu's word at +4 is the page the game shows (game_host.h).
    const gaddr page = GREF(std::uint32_t, fe.page_menu + 4);

    // Only pages this module copied are a mod's; any other page is the game'g_state.
    for (int i = 0; i < g_state.made; ++i) {
        // The game shows one of the entries' pages.
        if (page != 0 && page == g_state.pages[static_cast<std::size_t>(i)].page) {
            return i;
        }
    }

    return -1;
}

// NOLINTEND(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast)

// Keeps the page drawn for the window's draw; nothing when no page is open.
void publish(bool open) {
    const std::lock_guard lock(g_state.shown_lock);

    // An open page's picture is copied, so the window's draw never reads the canvas as it changes.
    if (open) {
        g_state.shown = g_state.canvas.pixels();
    } else {
        g_state.shown.clear();
    }
}

}  // namespace

void update(int loaded_overlay) {
    const openrac_front_end* fe = front_end();

    // Only the boot program (the title and its menus) has the Options list the entries are in.
    if (fe == nullptr || loaded_overlay != OPENRAC_OVERLAY_EXE || mods::menu_entry_count() == 0) {
        // A page open when the menus went has its picture taken away.
        if (g_state.open >= 0) {
            publish(false);
        }

        g_state.open = -1;
        g_state.closing = false;
        return;
    }

    build(*fe);
    list_entries(*fe);
    const int now = shown_entry(*fe);

    // Another page (or none of the mods') since the last frame: a new page starts afresh.
    if (now != g_state.open) {
        g_state.open = now;
        g_state.opened = true;
        g_state.closing = false;
        g_state.pressed = 0;

        // Only a mod's page is logged; going back to a game page is not.
        if (now >= 0) {
            log::info("mod menu: page \"{}\" opened", mods::menu_entry_label(now));
        }
    }

    // No page of a mod is shown, or its mod closed it and the game is going back.
    if (g_state.open < 0 || g_state.closing) {
        publish(g_state.open >= 0);
        return;
    }

    openrac_menu_frame frame{};

    frame.size = sizeof frame;
    frame.held = g_state.held;
    frame.pressed = g_state.pressed;
    frame.opened = g_state.opened ? 1u : 0u;
    g_state.pressed = 0;
    g_state.opened = false;
    g_state.canvas.clear(kBlank);

    // The mod closes its page: Triangle, at the next tick, takes the game back.
    if (mods::run_menu_page(g_state.open, frame)) {
        g_state.closing = true;
        g_state.press_in = 0;
    }

    publish(true);
}

void filter_pad(std::uint16_t& buttons) {
    const auto pressed = static_cast<std::uint16_t>(~buttons & g_state.previous);  // newly down

    g_state.previous = buttons;

    // With no page of a mod open, the pad is the game'g_state.
    if (g_state.open < 0) {
        return;
    }

    g_state.held = static_cast<std::uint16_t>(~buttons);
    g_state.pressed |= pressed;
    buttons = 0xFFFF;

    // Closing: Triangle down for one tick, then up; pressed again if the game has not gone back.
    if (g_state.closing) {
        // A press held last tick is let go first, so the game sees the next one go down.
        if (g_state.pressing) {
            g_state.pressing = false;
        } else if (g_state.press_in <= 0) {
            // The wait is over and the game has not gone back: press Triangle again.
            buttons = static_cast<std::uint16_t>(~kTriangle);
            g_state.pressing = true;
            g_state.press_in = kRetryTicks;
        } else {
            // The game may still be going back; wait before pressing again.
            --g_state.press_in;
        }
    }
}

bool is_open() {
    return g_state.open >= 0;
}

void draw(unsigned framebuffer, int width, int height) {
    const std::lock_guard lock(g_state.shown_lock);

    // Nothing to draw without an open page, or on an empty frame.
    if (g_state.shown.empty() || width <= 0 || height <= 0) {
        return;
    }

    // The page covers the whole frame, stretched.
    g_state.blit.draw(
        framebuffer, {g_state.shown, OPENRAC_MENU_WIDTH, OPENRAC_MENU_HEIGHT}, {0, 0, width, height}
    );
}

void release() {
    g_state.blit.release();
}

std::uint32_t text(int id) {
    const int i = id - kTextFirst;

    // An id of an entry made has its label; any other id is someone else'g_state.
    if (i < 0 || i >= g_state.made) {
        return 0;
    }

    return g_state.pages[static_cast<std::size_t>(i)].label;
}

void rect(int x, int y, int width, int height, std::uint32_t rgba) {
    g_state.canvas.fill(x, y, width, height, rgba);
}

void text_at(int x, int y, int size, std::uint32_t rgba, const char* text) {
    g_state.canvas.draw_text(x, y, text != nullptr ? text : "", rgba, size);
}

}  // namespace openrac::frontend::mod_menu
