// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mods' pages of mod_ui.h: the copies of the game's pages and widgets in game memory, the main
// menu's rows, the texts, the port's own cursor and input on a mod's page, the question, and the
// stretch of a page's frames to its texts. The page menu's layout is in the comment below.

#include "mod_ui.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "common/log.h"
#include "exit_menu.h"
#include "menu_fit.h"
#include "mod_menu_rows.h"
#include "mods.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/openrac_mod.h"
#include "options_menu.h"

namespace openrac::frontend::mod_ui {

namespace {

// Ratchet & Clank's page menu (rac1-decomp pause.c and include/structs/menu.h). A page is {seq[14], back,
// state, focus, screen[14], ...}: screen i is drawn in the frame of frame moby i, which plays the
// page's seq i. The main menu's three items are one-item text lists in slots 2, 3 and 4 at seqs 16,
// 17 and 18, the rows of the pause menu's root at 49-pixel steps; 19 and 20 are the two rows below,
// and slots 5 and 7 are free (slot 6 draws only with the Goodies). The page is data: its rows are
// put in the new order, each widget in its row's slot, the cursor's up and down links redone, and a
// mod's item is a copy of the Options item that opens its page (action 3).

// MenuSystem: its state (1 while a page switch runs), the page shown, the page asked for, the
// switch's timer (12 at its start), the page it left, the memory card prompt's kind.
constexpr gaddr kState = 0x00;
constexpr gaddr kCurrent = 0x04;
constexpr gaddr kNext = 0x08;
constexpr gaddr kTimer = 0x14;
constexpr gaddr kPrevious = 0xD0;
constexpr gaddr kPromptKind = 0xD4;
constexpr std::int32_t kSwitching = 1;
constexpr std::int32_t kSwitchTicks = 12;

// MenuPage: the frame mobys' seqs, back, focus, screens, pending focus; its size.
constexpr gaddr kSeqs = 0x00;
constexpr gaddr kBack = 0x38;
constexpr gaddr kFocus = 0x40;
constexpr gaddr kScreens = 0x44;
constexpr gaddr kPending = 0x80;
constexpr gaddr kPageBytes = 0x88;

// MenuScreen: update, enter, leave, its moby (for the sounds); a text list's flags, items, up and
// down, cursor and scroll; a label's text. What of each kind is copied.
constexpr gaddr kUpdate = 0x00;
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
constexpr gaddr kWidgetBytes = 0x58;
constexpr gaddr kListBytes = 0x48;

// A text list's item: label, action, argument, sublabel, timer. The actions: none (drawn dim),
// open the page in the argument, and one the game ignores (drawn as any; the port acts on it).
constexpr gaddr kItemBytes = 12;
constexpr std::int16_t kActionNone = 0;
constexpr std::int16_t kActionPage = 3;
constexpr std::int16_t kActionIgnored = 0x7F;

// A list's flags: rows as high as the font (0x10), centred (0x400); a footer's: drops to the small
// font when a line is too wide for its frame (0x20000), which the game then keeps (8).
constexpr std::uint32_t kListRows = 0x10u | 0x400u;
constexpr std::uint32_t kFooterShrinks = 0x20000u;
constexpr std::uint32_t kSmallFont = 0x8u;

// The page's slots: filler, filler, title, list, footer.
constexpr int kTitleSlot = 2;
constexpr int kListSlot = 3;
constexpr int kFooterSlot = 4;

// The main menu's rows: the slot each is drawn in and its seq. The game's own are the first three,
// then the mods' and the port's Exit (exit_menu.h), last.
constexpr std::array<int, 5> kRowSlots = {2, 3, 4, 5, 7};
constexpr std::array<std::int32_t, 5> kRowSeqs = {16, 17, 18, 19, 20};
constexpr int kGameRows = 3;
static_assert(kGameRows + OPENRAC_UI_MAIN_ITEMS_MAX <= static_cast<int>(kRowSlots.size()));
// The game's items' names, in their rows' order (openrac_api.ui_main_item's `after`).
constexpr std::array<const char*, kGameRows> kGameItems =
    {OPENRAC_UI_NEW_GAME, OPENRAC_UI_LOAD_GAME, OPENRAC_UI_OPTIONS};

// The game's pages the mods' are made from: a first level (each main-menu item's own, from the
// Options page) and one second level (from the Language page) that every page under them shows.
constexpr int kFirstLevels = OPENRAC_UI_MAIN_ITEMS_MAX;
constexpr int kSecondLevel = kFirstLevels;
constexpr int kGamePages = kFirstLevels + 1;

// The texts' ids, past the game's (under 0x7000) and below the options page's (0x7E00): a game
// page's title, items and footer lines, then the main-menu labels and the question's answers.
constexpr int kTextFirst = 0x7C00;
constexpr int kPageTexts = 1 + OPENRAC_UI_ITEMS_MAX + OPENRAC_UI_FOOTER_MAX;
constexpr int kMainTexts = kTextFirst + kGamePages * kPageTexts;
constexpr int kYesText = kMainTexts + OPENRAC_UI_MAIN_ITEMS_MAX;
constexpr int kNoText = kYesText + 1;
constexpr int kTexts = kNoText + 1 - kTextFirst;
constexpr gaddr kTextBytes = 64;
// The memory card prompt's text (draw_prompt_box, prompt kinds 0 to 2), the question in its place.
constexpr int kPromptText = 0x4FB3;

// Pad 0's buttons (active low, the same bits as OPENRAC_PAD_*) and the cursor's repeat while
// a direction is held: the first after so many ticks, then one every so many.
constexpr std::uint16_t kUp = 0x0010;
constexpr std::uint16_t kRight = 0x0020;
constexpr std::uint16_t kDown = 0x0040;
constexpr std::uint16_t kLeft = 0x0080;
constexpr std::uint16_t kTriangle = 0x1000;
constexpr std::uint16_t kCross = 0x4000;
constexpr std::array<std::uint16_t, 4> kDirections = {kUp, kRight, kDown, kLeft};
constexpr int kRepeatAfter = 15;
constexpr int kRepeatEvery = 4;

// One of the game's pages the mods' are shown on, made once.
struct GamePage {
    // The page, its title, list and footer widgets, and the list's and footer's items, all copies.
    gaddr page = 0, title = 0, list = 0, footer = 0, items = 0, footer_items = 0;
    gaddr game_footer_items = 0;  // the game's hints (Select, Exit), shown with no footer
    // The footer's flags as copied, with the small-font drop the port's footers allow.
    std::uint32_t footer_flags = 0;
    std::vector<std::string> footer_shown;  // the footer's lines last put
};

// The frames' width. A widget's box is its frame moby's projected frame: the corners its update
// (settle_attachment_weight_and_update) puts in its pvars from its pose, its scale and its rows
// (+0xC0, the images of the model's axes), which draw_title_menu_pages projects
// (pause.c); the moby is drawn with the same rows. The menu's camera sits at the frames' own
// place, (256, 256, 64), and looks along x, the game's forward (reset_active_camera_position_and_
// basis): the frames stand 6 in front of it, and the screen's x is the world's y, its y the
// world's z. A mod's page stretches its title's, list's and footer's frames by one factor to fit
// its texts (menu_fit.h): each row's y times it and the moby moved along y so that the frame keeps
// its centre, with mode 0x100, the moby keeping rows of its own (the moby loop's func_0020ED48
// makes them from its angles otherwise). The frames' own widths, as the seqs of the Options and
// Language pages pose them, are known (kBases, measured), so a page is as wide as it needs from
// its first showing; a frame of another seq is learnt as a page shows it settled at stretch 1. A
// switch to or from a mod's page goes from one stretch to the other over its 12 ticks, as the
// frames fly; a page shown takes its own, and while it stays only grows with its texts. The game's
// own pages are left as the game made them.
constexpr gaddr kMobyPosition = 0x10;
constexpr gaddr kMobyMode = 0x34;
constexpr gaddr kMobySeq = 0x52;
constexpr gaddr kMobyAnimTime = 0x54;  // from a frame to the next, 0 to 1
constexpr gaddr kMobyFrame = 0x78;     // pvars: the frame's corners, then its box on the screen
constexpr gaddr kMobyRows = 0xC0;
constexpr gaddr kAcross = 4;  // a vector's y: the screen's x
constexpr gaddr kUpward = 8;  // a vector's z: the screen's y
constexpr std::uint16_t kOwnRows = 0x100;
constexpr std::uint16_t kRowFlipped = 0x8000;  // row 1 negated at each update: left alone
constexpr gaddr kCornerFirst = 0x00;
constexpr gaddr kCornerOpposite = 0x30;
constexpr gaddr kFrameX = 0x50;
constexpr gaddr kFrameWidth = 0x58;
constexpr std::array<int, 3> kFitSlots = {kTitleSlot, kListSlot, kFooterSlot};
// The fonts in the front end's table; the screen's width and its safe area, 5% in on each side.
constexpr int kNormalFont = 0;
constexpr int kLargeFont = 2;
// A glyph table: 256 characters of 4 bytes each (game_host.h).
constexpr gaddr kGlyphBytes = 256 * 4;
constexpr float kScreenWidth = 512.0f;
constexpr float kSafeLeft = kScreenWidth * 0.05f;
constexpr float kSafeRight = kScreenWidth * 0.95f;
// A page shown takes a new stretch this part of the way a tick.
constexpr float kEase = 0.3f;

// A frame moby stretched: its own y and its rows' own y, the stretch it has; and its frame's width
// as last measured at stretch 1, by seq.
struct Stretched {
    gaddr moby = 0;  // 0: not stretched
    // The moby's own y and its three rows' own y, put back when the stretch ends.
    float position_y = 0.0f;
    std::array<float, 3> row_y{};
    // The stretch the moby has now.
    float by = 1.0f;
    // The seq, width and x its frame last had at stretch 1, to tell a settled frame; -1 before.
    int seen_seq = -1;
    float seen_width = 0.0f, seen_x = 0.0f;
};

// A frame's own width and its centre on the screen, as its seq leaves it (0: not seen yet).
struct Base {
    // In screen pixels.
    float width = 0.0f, centre = 0.0f;
};

// The frames of the pages a mod's are made from, settled, as measured in PAL and NTSC-U (the same
// in both): the Options page's title, list and footer (seqs 190 to 192), the Language page's (193
// to 195). Each centred on the screen.
struct KnownBase {
    // A frame moby's seq and its frame's width in screen pixels (measured).
    int seq;
    float width;
};

// The screen x the known frames are centred on (measured).
constexpr float kBaseCentre = 256.5f;
constexpr std::array<KnownBase, 6> kBases = {{
    {190, 127.0f},
    {191, 127.0f},
    {192, 127.0f},
    {193, 163.0f},
    {194, 151.0f},
    {195, 127.0f},
}};

// What a mod page's texts need of the title, the list and the footer, at a revision of it.
struct Needs {
    // The page's revision these widths were measured at, and whether they have been.
    std::uint64_t revision = 0;
    bool known = false;
    // The width the title, the list and the footer need, in screen pixels.
    std::array<float, kFitSlots.size()> width{};
};

// The stretch of the frames of the mod page shown, and what was measured to choose it.
struct Fit {
    // The title's, list's and footer's frame mobys as stretched.
    std::array<Stretched, kFitSlots.size()> slots{};
    // Each seq's frame as measured, by seq; a seq past the array is not measured.
    std::array<Base, 256> bases{};
    std::vector<Needs> needs;  // by mod page
    float by = 1.0f;           // the stretch the frames have
    // A switch's stretch at its start and at its end, and the stretch the page shown aims for.
    float from = 1.0f, to = 1.0f, goal = 1.0f;
    float logged = 0.0f;  // the stretch last logged
    // True while a page switch carries the frames from `from` to `to`.
    bool switching = false;
    int game = -1, page = -1;  // the page shown whose stretch it is
};

// A switch to or from the main menu, in its ticks (the first is 1): the game's rows shrink to their
// smallest by tick 4 going away (frames 1 to 3 of their flight) and are smallest at tick 6 coming
// back (the same frames backwards), where the rows below them are merged into Options; they part
// from it over the 3 ticks before (away) or after (back). And how far below the screen their mobys
// are put while out of sight, past the 4 units a moby may move between two ticks and still be drawn
// part way (frontend/geometry.cpp).
constexpr float kMergedAway = 4.0f;
constexpr float kMergedBack = 6.0f;
constexpr float kPartTicks = 3.0f;
constexpr float kHiddenBelow = 100.0f;

// The main menu's rows raised as a block, so that the rows under the game's leave it centred where
// the game's three were: each row's frame moby moved up along z (the screen's y) by `by` of
// `height`, half the extra rows' height (the game's rows' step, learnt from their frames once they
// are settled). A moby's own z is taken again whenever the game moved it since (a switch's flight),
// so the rows only ever sit `height` above where the game puts them.
struct Raise {
    std::array<gaddr, kRowSlots.size()> moby{};  // 0: not moved
    // Each row's z as the game last put it, and the z this module put.
    std::array<float, kRowSlots.size()> own_z{}, put_z{};
    float height = 0.0f;  // 0: none seen yet
    float step = 0.0f;    // from one row to the next, along with the height
    bool learnt = false;  // the height of the settled rows
    // The part of `height` the rows are raised by now.
    float by = 0.0f;
};

// The module's state, all on the game's thread (assumed): the pages made, the main menu's rows, the
// page shown, the question, the pad, the stretch and the raise.
struct State {
    // True once build has put everything in game memory.
    bool built = false;
    // The game pages the mods' pages are shown on: the first levels, then the second.
    std::array<GamePage, kGamePages> pages{};
    // The mods' main-menu widgets and their items, in game memory.
    std::array<gaddr, OPENRAC_UI_MAIN_ITEMS_MAX> main_widgets{}, main_items{};
    gaddr prompt = 0;  // the prompt widget, a question's drawing
    gaddr texts = 0;   // kTexts strings of kTextBytes
    // The question's text in game memory, in the prompt's place (text()).
    gaddr question = 0;
    bool patched = false;                         // the main menu has the mods' rows
    std::array<gaddr, kRowSlots.size()> rows{};   // the main menu's widgets, by row
    std::array<gaddr, kGameRows> game_widgets{};  // the game's items' widgets, by row
    gaddr exit_widget = 0, exit_item = 0;         // the port's Exit row
    int extra_rows = 0;                           // the rows under the game's: the mods' and Exit
    int second = -1;                              // the mod page the second level shows
    int game = -1;             // the game page on the screen (pages' index), or -1
    int shown = -1;            // the mod page on the screen, or -1
    bool asking = false;       // a question is open
    std::uint32_t tag = 0;     // its tag
    std::string asked;         // its text, UTF-8
    std::int32_t kind = 0;     // the prompt kind it replaced
    gaddr follow_page = 0;     // whose seqs the rows below fly a switch with (follow_switch)
    bool follow_out = false;   // that switch goes away from the main menu
    bool follow_seen = false;  // it began
    std::array<std::int32_t, OPENRAC_UI_MAIN_ITEMS_MAX> follow_seqs{};  // the page's own
    std::uint16_t previous = 0xFFFF;  // pad 0 as last seen (active low)
    // Pad 0's buttons down now, and those that went down since the page last read them.
    std::uint16_t held = 0, pressed = 0;
    std::uint16_t swallow = 0;  // held as a page left: kept from the game until let go
    // The ticks each direction has been held, for the cursor's repeat.
    std::array<int, kDirections.size()> held_for{};
    // The stretch of the frames of a mod's page.
    Fit fit;
    // The main menu's rows raised as a block.
    Raise raise;
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the mods' pages' free functions carry no state pointer (11.4)

// The one state of the module; see State.
State g_state;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// The game's front end, when its program describes what the pages are made of.
const openrac_front_end* front_end() {
    const openrac_front_end* fe = openrac_game_front_end;

    return fe != nullptr && fe->main_page != 0 && fe->options_page != 0 && fe->language_page != 0
                   && fe->language_title != 0 && fe->language_list != 0 && fe->prompt != 0
                   && fe->page_menu != 0 && fe->menu_cue != nullptr
                   && fe->panel_animation != nullptr
               ? fe
               : nullptr;
}

// NOLINTBEGIN(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast): GREF and G, guest.h's C macros, cast through void*

// Returns the 32-bit word at `at` in game memory.
std::uint32_t word(gaddr at) {
    return GREF(std::uint32_t, at);
}

// Writes `value` as the 32-bit word at `at` in game memory.
void put_word(gaddr at, std::uint32_t value) {
    GREF(std::uint32_t, at) = value;
}

// Returns where text `id`'s string is kept in game memory.
gaddr text_at(int id) {
    return g_state.texts + kTextBytes * static_cast<gaddr>(id - kTextFirst);
}

// A text as the game shows it: UTF-8 made the game's letters (options_menu::game_text), the pad
// glyphs kept, any other control character a space, as long as a text's room.
std::string game_line(const std::string& utf8) {
    std::string text = options_menu::game_text(utf8);

    // The pad glyphs are the codes 0x10 to 0x19 (assumed); other codes under 0x20 become spaces.
    std::replace_if(
        text.begin(),
        text.end(),
        [](char c) {
            const auto u = static_cast<unsigned char>(c);
            return u < 0x20 && (u < 0x10 || u > 0x19);
        },
        ' '
    );
    text.resize(std::min<std::size_t>(text.size(), kTextBytes - 1));

    return text;
}

// Writes `utf8`, as the game shows it, into text `id`'s room.
void put_text(int id, const std::string& utf8) {
    std::snprintf(static_cast<char*>(G(text_at(id))), kTextBytes, "%s", game_line(utf8).c_str());
}

// Writes a text list item at `at`: the label's text id, the action and its argument, then a
// sublabel and a timer of 0.
void put_item(gaddr at, int text, std::int16_t action, std::uint32_t arg) {
    GREF(std::int16_t, at) = static_cast<std::int16_t>(text);
    GREF(std::int16_t, at + 2) = action;
    GREF(std::uint32_t, at + 4) = arg;
    GREF(std::int16_t, at + 8) = 0;
    GREF(std::int16_t, at + 10) = 0;
}

// Returns the text id of game page `game`'s entry `index`: 0 its title, then its items, then its
// footer lines.
int page_text(int game, int index) {
    return kTextFirst + game * kPageTexts + index;
}

// A copy of `from`'s `bytes` in a new widget.
gaddr copy_widget(gaddr from, gaddr bytes) {
    const gaddr to = openrac_guest_static(kWidgetBytes);

    std::memset(G(to), 0, kWidgetBytes);
    std::memcpy(G(to), G(from), bytes);
    return to;
}

// One of the pages the mods' are shown on: a copy of `page` (the Options page or the Language
// page), its title the Language page's label, its list the Language page's text list with no
// update (the port moves its cursor), its footer the page's own hints with items of the mod's.
void make_page(GamePage& g, int game, const openrac_front_end& fe, gaddr page) {
    g.page = openrac_guest_static(kPageBytes);
    std::memcpy(G(g.page), G(page), kPageBytes);
    g.title = copy_widget(fe.language_title, kWidgetBytes);
    g.list = copy_widget(fe.language_list, kListBytes);
    // A page's screens are 4-byte words, one a slot.
    g.footer = copy_widget(word(page + kScreens + 4 * kFooterSlot), kListBytes);
    g.items = openrac_guest_static(kItemBytes * (OPENRAC_UI_ITEMS_MAX + 1));
    g.footer_items = openrac_guest_static(kItemBytes * (OPENRAC_UI_FOOTER_MAX + 1));
    std::memset(G(g.items), 0, std::size_t{kItemBytes} * (OPENRAC_UI_ITEMS_MAX + 1));
    std::memset(G(g.footer_items), 0, std::size_t{kItemBytes} * (OPENRAC_UI_FOOTER_MAX + 1));
    g.game_footer_items = word(g.footer + kListItems);
    g.footer_flags = word(g.footer + kListFlags) | kFooterShrinks;
    put_word(g.title + kLabelText, static_cast<std::uint32_t>(page_text(game, 0)));
    put_word(g.list + kUpdate, 0);
    put_word(g.list + kEnter, 0);
    put_word(g.list + kLeave, 0);
    put_word(g.list + kListFlags, kListRows);
    put_word(g.list + kListItems, g.items);
    put_word(g.list + kListUp, 0);
    put_word(g.list + kListDown, 0);
    put_word(g.list + kListCursor, 0);
    put_word(g.list + kListScroll, 0);
    put_word(g.footer + kListFlags, g.footer_flags);
    put_word(g.page + kScreens + 4 * kTitleSlot, g.title);
    put_word(g.page + kScreens + 4 * kListSlot, g.list);
    put_word(g.page + kScreens + 4 * kFooterSlot, g.footer);
    put_word(g.page + kFocus, g.list);
    put_word(g.page + kPending, 0);
}

// Everything in game memory, once (statics made later would stop the mods' warm snapshots).
void build(const openrac_front_end& fe) {
    // Statics made after the first call would stop the mods' warm snapshots, so this runs once.
    if (g_state.built) {
        return;
    }

    g_state.built = true;

    // The known frames' widths are there from the start, so a page fits its texts when first shown.
    for (const KnownBase& b : kBases) {
        g_state.fit.bases[static_cast<std::size_t>(b.seq)] = {b.width, kBaseCentre};
    }

    g_state.texts = openrac_guest_static(kTextBytes * kTexts);
    // The question has the room of four texts.
    g_state.question = openrac_guest_static(kTextBytes * 4);
    std::memset(G(g_state.texts), 0, std::size_t{kTextBytes} * kTexts);
    std::memset(G(g_state.question), 0, std::size_t{kTextBytes} * 4);

    // Each main-menu item gets its own copy of the Options page, going back to the main menu.
    for (int i = 0; i < kFirstLevels; ++i) {
        make_page(g_state.pages[static_cast<std::size_t>(i)], i, fe, fe.options_page);
        put_word(g_state.pages[static_cast<std::size_t>(i)].page + kBack, fe.main_page);
    }

    make_page(g_state.pages[kSecondLevel], kSecondLevel, fe, fe.language_page);
    // The prompt: drawn only (its update would go back outside the memory card's flow).
    g_state.prompt = copy_widget(fe.prompt, kWidgetBytes);
    put_word(g_state.prompt + kUpdate, 0);
    put_word(g_state.prompt + kEnter, 0);
    put_word(g_state.prompt + kLeave, 0);
    put_text(kYesText, OPENRAC_UI_CROSS " Yes");
    put_text(kNoText, OPENRAC_UI_TRIANGLE " No");
}

// The main menu as the game made it: three one-item lists in slots 2 to 4 at seqs 16 to 18, the
// slots of the rows below empty and parked.
bool main_menu_is_the_games(gaddr page) {
    // The game's three rows sit in their slots at their seqs.
    for (int r = 0; r < kGameRows; ++r) {
        const auto slot = static_cast<gaddr>(kRowSlots[static_cast<std::size_t>(r)]);

        // Another seq or an empty slot is not the menu as the game made it.
        if (GREF(std::int32_t, page + kSeqs + 4 * slot) != kRowSeqs[static_cast<std::size_t>(r)]
            || word(page + kScreens + 4 * slot) == 0) {
            return false;
        }
    }

    // The slots of the rows below are empty as the game leaves them.
    for (std::size_t r = kGameRows; r < kRowSlots.size(); ++r) {
        const auto slot = static_cast<gaddr>(kRowSlots[r]);

        // A filled slot below is not the menu as the game made it.
        if (word(page + kScreens + 4 * slot) != 0) {
            return false;
        }
    }

    return true;
}

// Puts the main menu's rows (g_state.rows: the game's, the mods' and Exit) in their slots of `page`, the
// cursor going round them in order.
void put_rows(gaddr page) {
    const auto n =
        static_cast<std::size_t>(kGameRows) + static_cast<std::size_t>(g_state.extra_rows);

    // Each row goes in its slot at its seq, linked to the rows above and below, wrapping round.
    for (std::size_t r = 0; r < n; ++r) {
        const auto slot = static_cast<gaddr>(kRowSlots[r]);

        GREF(std::int32_t, page + kSeqs + 4 * slot) = kRowSeqs[r];
        put_word(page + kScreens + 4 * slot, g_state.rows[r]);
        put_word(g_state.rows[r] + kListUp, g_state.rows[(r + n - 1) % n]);
        put_word(g_state.rows[r] + kListDown, g_state.rows[(r + 1) % n]);
    }
}

// Makes the port's Exit row: a copy of the main menu's Options widget `options` whose one item
// opens the question page (exit_menu.h), as a mod's item opens its page.
gaddr make_exit_row(const openrac_front_end& fe, gaddr options) {
    // The item and the empty item that ends the list.
    g_state.exit_item = openrac_guest_static(kItemBytes * 2);
    std::memset(G(g_state.exit_item), 0, std::size_t{kItemBytes} * 2);
    put_item(
        g_state.exit_item,
        exit_menu::text_id(exit_menu::kExit),
        kActionPage,
        exit_menu::title_page(fe)
    );
    g_state.exit_widget = copy_widget(options, kListBytes);
    put_word(g_state.exit_widget + kListItems, g_state.exit_item);

    return g_state.exit_widget;
}

// The main menu with the mods' rows: each after the game's item it names (in the order added),
// then the port's Exit (a copy of the Options item opening its question, exit_menu.h) where a slot
// is left (with two mods' rows there is none), every widget in its row's slot, the cursor going
// round them in order.
// NOLINTNEXTLINE(readability-function-size): patch_main holds rac1's addresses; that logic is P3-02's
void patch_main(const openrac_front_end& fe) {
    const gaddr page = fe.main_page;

    // Quit Game puts the boot program's data back (rac1 boot.c), the main menu's three rows with
    // it: the rows made the first time go back in.
    if (g_state.patched) {
        // A main menu the game made again has lost the rows; with rows to add, they go back in.
        if (g_state.extra_rows > 0 && main_menu_is_the_games(page)) {
            put_rows(page);
            log::info("mod ui: the main menu's rows put back after the game made it again");
        }

        return;
    }

    g_state.patched = true;

    // Rows go only into the menu as the game made it; another's is left alone.
    if (!main_menu_is_the_games(page)) {
        log::warn("mod ui: the main menu is not the game's three items; its items are left out");
        return;
    }

    std::vector<gaddr> rows;

    // The game's rows come first, in their order.
    for (int r = 0; r < kGameRows; ++r) {
        g_state.game_widgets[static_cast<std::size_t>(r)] =
            word(page + kScreens + 4 * static_cast<gaddr>(kRowSlots[static_cast<std::size_t>(r)]));
        rows.push_back(g_state.game_widgets[static_cast<std::size_t>(r)]);
    }

    const gaddr options = g_state.game_widgets[kGameRows - 1];
    const int count = std::min(mods::ui_main_item_count(), OPENRAC_UI_MAIN_ITEMS_MAX);

    // Each mod's item is a copy of the Options item that opens its own first-level page.
    for (int i = 0; i < count; ++i) {
        const mods::UiMainItem& item = *mods::ui_main_item(i);
        const auto index = static_cast<std::size_t>(i);

        // The item and the empty item that ends the list.
        g_state.main_items[index] = openrac_guest_static(kItemBytes * 2);
        std::memset(G(g_state.main_items[index]), 0, std::size_t{kItemBytes} * 2);
        put_text(kMainTexts + i, item.label);
        put_item(g_state.main_items[index], kMainTexts + i, kActionPage, g_state.pages[index].page);
        g_state.main_widgets[index] = copy_widget(options, kListBytes);
        put_word(g_state.main_widgets[index] + kListItems, g_state.main_items[index]);
        // After the game's item it names and the mods' already after it.
        const auto game = std::find_if(kGameItems.begin(), kGameItems.end(), [&](const char* n) {
            return item.after == n;
        });
        const gaddr after =
            g_state.game_widgets[static_cast<std::size_t>(game - kGameItems.begin())];
        auto at = std::find(rows.begin(), rows.end(), after) + 1;

        // Mods' rows already after that item stay ahead of this one, in the order added.
        while (at != rows.end()
               && std::find(g_state.main_widgets.begin(), g_state.main_widgets.end(), *at)
                      != g_state.main_widgets.end()) {
            ++at;
        }

        rows.insert(at, g_state.main_widgets[index]);
    }

    // Exit last, in a free row's slot: two mods' rows take both.
    if (rows.size() < kRowSlots.size()) {
        rows.push_back(make_exit_row(fe, options));
    } else {
        log::warn("mod ui: the main menu's rows are the mods'; Exit is left out");
    }

    g_state.extra_rows = static_cast<int>(rows.size()) - kGameRows;
    std::copy(rows.begin(), rows.end(), g_state.rows.begin());
    put_rows(page);

    log::info(
        "mod ui: {} item(s) in the main menu{}", count, g_state.exit_widget != 0 ? ", and Exit" : ""
    );
}

// The frame moby in panel slot `slot`, or 0.
gaddr panel(const openrac_front_end& fe, int slot) {
    // The panel slots are 4-byte words in game memory.
    return word(fe.panel_slots + 4 * static_cast<gaddr>(slot));
}

// The seq page `page` gives slot `slot` in a switch.
std::int32_t& page_seq(gaddr page, int slot) {
    // A page's seqs are 4-byte words, one a slot.
    return GREF(std::int32_t, page + kSeqs + 4 * static_cast<gaddr>(slot));
}

// A page switch to or from the main menu: the rows below the game's fly as Options does. The game
// gives every slot its seq when the switch begins (update_title_menu), from the page coming (its
// seqs from the first frame) or, going back, from the page leaving (its own, played backwards from
// the last): the main menu's own rows morph into that page's frames and back, and the rows below
// would play the page's seqs for their slots, which park them off the screen to the left. So once
// the game asked for such a switch, before it begins, that page's seqs for those slots are Options'
// for the switch, and the game plays them in step with Options' own. raise_rows moves them: away,
// they merge into Options as the frames shrink and are then out of sight; back, out of sight until
// Options' frame is at its smallest, then out of it, growing with it into their own. Once the
// switch is over the page has its seqs back and the rows their own, settled: parked on the page (as
// the page's seqs leave them), or the row on the main menu (its seq's first frame, as the game's
// open leaves it). Called after all that may ask for a switch, so that none begins unseen.
// NOLINTNEXTLINE(readability-function-size): follow_switch holds rac1's addresses; that logic is P3-02's
void follow_switch(const openrac_front_end& fe) {
    const gaddr menu = fe.page_menu;
    const bool switching = GREF(std::int32_t, menu + kState) == kSwitching;
    const gaddr current = word(menu + kCurrent);
    const gaddr next = word(menu + kNext);
    const int options = kRowSlots[static_cast<std::size_t>(kGameRows - 1)];

    // A switch asked for and not begun yet, with rows below the game's, may need to borrow seqs.
    if (g_state.follow_page == 0 && !switching && next != 0 && g_state.extra_rows > 0) {
        const bool out = current == fe.main_page && next != fe.main_page;

        const bool back = next == fe.main_page && current != 0 && current != fe.main_page
                          && word(current + kBack) == fe.main_page;
        // The page that lends its seqs, if any.
        gaddr page = 0;

        // Going away, the page coming lends its seqs; coming back, the page leaving does.
        if (out) {
            page = next;
        } else if (back) {
            page = current;
        }

        // The rows below take Options' seq for the switch; their own are kept to give back.
        for (int r = 0; page != 0 && r < g_state.extra_rows; ++r) {
            std::int32_t& seq = page_seq(
                page, kRowSlots[static_cast<std::size_t>(kGameRows) + static_cast<std::size_t>(r)]
            );

            g_state.follow_seqs[static_cast<std::size_t>(r)] = seq;
            seq = page_seq(page, options);
        }

        g_state.follow_page = page;
        g_state.follow_out = out;
        g_state.follow_seen = false;
    }

    g_state.follow_seen = g_state.follow_seen || (g_state.follow_page != 0 && switching);

    // The switch over (or not made): the page's seqs back, and the rows their own.
    if (g_state.follow_page != 0 && !switching && next == 0) {
        // Each row below gets its own seq back on the page.
        for (int r = 0; r < g_state.extra_rows; ++r) {
            const int slot =
                kRowSlots[static_cast<std::size_t>(kGameRows) + static_cast<std::size_t>(r)];
            const std::int32_t own = g_state.follow_seqs[static_cast<std::size_t>(r)];

            page_seq(g_state.follow_page, slot) = own;

            // A switch away that ran: the row plays the page's own seq, parked where it leaves it.
            if (g_state.follow_seen && g_state.follow_out && current == g_state.follow_page) {
                fe.panel_animation(slot, own, 1, 1.0f);
            } else if (g_state.follow_seen && !g_state.follow_out && current == fe.main_page) {
                // Its seq's first frame, held: the main menu's seqs fly the rows in played
                // backwards (the last frame is off the screen to the left), and a frame moby whose
                // seq ended backwards keeps its time at 1 (quad_moby_update), which would show the
                // second frame.
                fe.panel_animation(
                    slot,
                    kRowSeqs[static_cast<std::size_t>(kGameRows) + static_cast<std::size_t>(r)],
                    0,
                    0.0f
                );

                // Only a slot with a frame moby has a time to hold at the first frame.
                if (panel(fe, slot) != 0) {
                    GREF(float, panel(fe, slot) + kMobyAnimTime) = 0.0f;
                }
            }
        }

        g_state.follow_page = 0;
    }
}

// The menus gone: a page whose seqs a switch borrowed has them back.
void unfollow() {
    // Only a page whose seqs were borrowed has any to give back.
    for (int r = 0; g_state.follow_page != 0 && r < g_state.extra_rows; ++r) {
        page_seq(
            g_state.follow_page,
            kRowSlots[static_cast<std::size_t>(kGameRows) + static_cast<std::size_t>(r)]
        ) = g_state.follow_seqs[static_cast<std::size_t>(r)];
    }

    g_state.follow_page = 0;
}

// The game page `page` is, or -1.
int game_page_of(gaddr page) {
    // A null page is none of the copies made here.
    for (int g = 0; page != 0 && g < kGamePages; ++g) {
        // The page shown is one of the copies made here.
        if (g_state.pages[static_cast<std::size_t>(g)].page == page) {
            return g;
        }
    }

    return -1;
}

// The mod page a game page shows: a first level its main-menu item's, the second the one opened.
int mod_page_of(int game) {
    // A screen that is not one of the copies shows no mod's page.
    if (game < 0) {
        return -1;
    }

    // The second level shows whichever page was opened from a first level.
    if (game == kSecondLevel) {
        return g_state.second;
    }

    const mods::UiMainItem* item = mods::ui_main_item(game);

    // A main-menu item no mod made has no page.
    return item != nullptr ? item->page : -1;
}

// An item's line: a choice's label and value, with Left and Right's marks under the cursor.
std::string item_line(const mods::UiItem& item, bool under_cursor) {
    // Only a choice with values has a value to show; any other item is its label.
    if (item.kind != OPENRAC_UI_CHOICE || item.choices.empty()) {
        return item.label;
    }

    const std::string& value =
        item.choices[std::min<std::size_t>(item.choice, item.choices.size() - 1)];
    // The marks show that Left and Right change the item under the cursor.
    const std::string shown = under_cursor ? "< " + value + " >" : value;

    // A choice without a label shows its value alone.
    return item.label.empty() ? shown : item.label + "  " + shown;
}

// A mod's page as the mods read it (mod_menu_rows.h): the `count` items from `first` that are on the
// screen, or the `question` asked on it, whose rows, if any, the caller adds.
mods::menu_rows::Shown shown_rows(
    const mods::UiPage& page, int first, int count, const std::string* question
) {
    mods::menu_rows::Shown out;

    out.title = page.title;

    // A question takes the place of the items.
    if (question != nullptr) {
        out.question = *question;
        return out;
    }

    out.first = first;
    out.total = static_cast<int>(page.items.size());

    // Each item on the screen is a row.
    for (int at = first; at < std::min(first + count, out.total); ++at) {
        const mods::UiItem& item = page.items[static_cast<std::size_t>(at)];
        mods::menu_rows::Row row;

        row.item = at;
        row.label = item.label;
        row.kind = item.kind == OPENRAC_UI_CHOICE ? OPENRAC_MENU_ROW_CHOICE
                   : item.kind == OPENRAC_UI_TEXT ? OPENRAC_MENU_ROW_TEXT
                                                  : OPENRAC_MENU_ROW_BUTTON;
        row.flags = (at == page.cursor ? OPENRAC_MENU_ROW_SELECTED : 0u)
                    | ((item.flags & OPENRAC_UI_DISABLED) != 0 ? OPENRAC_MENU_ROW_DISABLED : 0u);

        // Only a choice has a value.
        if (item.kind == OPENRAC_UI_CHOICE && !item.choices.empty()) {
            row.value = item.choices[std::min<std::size_t>(item.choice, item.choices.size() - 1)];
        }

        out.rows.push_back(std::move(row));
    }

    return out;
}

// Game page `game` shows mod page `page`: its title, items and cursor, and its footer (the yes and
// no of a question, the mod's lines, or the game's hints).
// NOLINTNEXTLINE(readability-function-size): show holds rac1's addresses; that logic is P3-02's
void show(int game, int page) {
    GamePage& g = g_state.pages[static_cast<std::size_t>(game)];
    const mods::UiPage* p = mods::ui_page(page);
    static const mods::UiPage empty;
    // A page no mod has made shows empty.
    const mods::UiPage& content = p != nullptr ? *p : empty;

    put_text(page_text(game, 0), content.title);
    const int count = std::min<int>(static_cast<int>(content.items.size()), OPENRAC_UI_ITEMS_MAX);

    // The page on the screen is what the mods read; one of them may draw its rows in the game's
    // place, whose lines are then empty (from the switch to the page on).
    const bool drawn_by_mod =
        game == g_state.game && page == g_state.shown
            ? mods::menu_rows::publish(
                  OPENRAC_MENU_PAGES,
                  shown_rows(content, 0, count, g_state.asking ? &g_state.asked : nullptr)
              )
            : mods::menu_rows::taken(OPENRAC_MENU_PAGES);

    // Each item's line goes in its text, and the list's item points at it.
    for (int i = 0; i < count; ++i) {
        const mods::UiItem& item = content.items[static_cast<std::size_t>(i)];
        const int id = page_text(game, 1 + i);

        put_text(id, drawn_by_mod ? std::string() : item_line(item, i == content.cursor));
        // Disabled ones dim, as the game's locked entries; lines of text as the rest.
        const std::int16_t action =
            (item.flags & OPENRAC_UI_DISABLED) != 0 ? kActionNone : kActionIgnored;
        put_item(g.items + kItemBytes * static_cast<gaddr>(i), id, action, 0);
    }

    // An item without a label ends the list.
    std::memset(G(g.items + kItemBytes * static_cast<gaddr>(count)), 0, kItemBytes);
    put_word(
        g.list + kListCursor,
        // The cursor stays on an item, so the list's cursor never points past them.
        static_cast<std::uint32_t>(std::clamp(content.cursor, 0, std::max(count - 1, 0)))
    );
    // The footer: the answers while a question is open, else the mod's lines, else the game's
    // hints. A footer that changed starts in its large font again.
    const bool answers = g_state.asking && game == g_state.game;

    // The key tells when the footer changed; a question's key is a line no mod's footer has.
    const std::vector<std::string> key =
        answers ? std::vector<std::string>{std::string(1, '\x01')} : content.footer;

    // A changed footer starts in the large font again; the game drops it if a line is too wide.
    if (key != g.footer_shown) {
        g.footer_shown = key;
        put_word(g.footer + kListFlags, g.footer_flags & ~kSmallFont);
    }

    std::vector<int> ids;

    // A question's footer is its two answers.
    if (answers) {
        ids = {kYesText, kNoText};
    }

    // Without a question, the mod's footer lines, as many as fit.
    for (std::size_t i = 0; !answers && i < content.footer.size() && i < OPENRAC_UI_FOOTER_MAX;
         ++i) {
        ids.push_back(page_text(game, 1 + OPENRAC_UI_ITEMS_MAX + static_cast<int>(i)));
        put_text(ids.back(), content.footer[i]);
    }

    // Each line is a dim item of the footer's list.
    for (std::size_t i = 0; i < ids.size(); ++i) {
        put_item(g.footer_items + kItemBytes * static_cast<gaddr>(i), ids[i], kActionNone, 0);
    }

    // An item without a label ends the list.
    std::memset(G(g.footer_items + kItemBytes * static_cast<gaddr>(ids.size())), 0, kItemBytes);
    // With no lines the footer shows the game's own hints.
    put_word(g.footer + kListItems, ids.empty() ? g.game_footer_items : g.footer_items);
}

// Returns font `font`'s glyph table in game memory.
std::span<const std::uint8_t> glyphs(const openrac_front_end& fe, int font) {
    return {static_cast<const std::uint8_t*>(G(fe.fonts[font])), kGlyphBytes};
}

// Returns the width of `utf8` as the game shows it, in `font`.
int shown_width(const std::string& utf8, std::span<const std::uint8_t> font) {
    return menu_fit::text_width(game_line(utf8), font);
}

// The widths page `p`'s items need in font `normal`, one a line: a choice once for each of its
// values, under the cursor with its marks.
std::vector<int> item_widths(const mods::UiPage& p, std::span<const std::uint8_t> normal) {
    std::vector<int> items;
    const auto count = std::min<std::size_t>(p.items.size(), OPENRAC_UI_ITEMS_MAX);

    // Each item is measured as the list shows it.
    for (std::size_t i = 0; i < count; ++i) {
        mods::UiItem item = p.items[i];

        // An item that is not a choice with values is measured as its line.
        if (item.kind != OPENRAC_UI_CHOICE || item.choices.empty()) {
            items.push_back(shown_width(item_line(item, false), normal));
            continue;
        }

        // A choice is as wide as its widest value, measured under the cursor with its marks.
        for (std::size_t c = 0; c < item.choices.size(); ++c) {
            item.choice = static_cast<std::uint32_t>(c);
            items.push_back(shown_width(item_line(item, true), normal));
        }
    }

    return items;
}

// The widths mod page `page`'s texts need: its title in the large font (the label's), its items in
// the list's (a choice with each of its values under the cursor, the widest of them) and its
// footer's lines in the footer's normal font.
const std::array<float, kFitSlots.size()>& needs(const openrac_front_end& fe, int page) {
    static const std::array<float, kFitSlots.size()> none{};
    const mods::UiPage* p = mods::ui_page(page);

    // Without the page or the fonts nothing can be measured, so no width is needed.
    if (p == nullptr || page < 0 || fe.fonts[kNormalFont] == 0 || fe.fonts[kLargeFont] == 0) {
        return none;
    }

    auto& all = g_state.fit.needs;

    // The cache grows to hold every page asked about.
    if (all.size() <= static_cast<std::size_t>(page)) {
        all.resize(static_cast<std::size_t>(page) + 1);
    }

    Needs& n = all[static_cast<std::size_t>(page)];

    // A page not changed since its widths were measured is not measured again.
    if (n.known && n.revision == p->revision) {
        return n.width;
    }

    const auto normal = glyphs(fe, kNormalFont);
    const std::array<int, 1> title = {shown_width(p->title, glyphs(fe, kLargeFont))};
    const std::vector<int> items = item_widths(*p, normal);
    std::vector<int> footer;

    // Each footer line the page shows is measured.
    for (std::size_t i = 0; i < p->footer.size() && i < OPENRAC_UI_FOOTER_MAX; ++i) {
        footer.push_back(shown_width(p->footer[i], normal));
    }

    n.known = true;
    n.revision = p->revision;
    n.width = {
        menu_fit::needed_width(title, menu_fit::kTitlePadding),
        menu_fit::needed_width(items, menu_fit::kListPadding),
        menu_fit::needed_width(footer, menu_fit::kFooterPadding),
    };

    return n.width;
}

// The stretch game page `game` takes for the mod page it shows (1 for one of the game's): its
// texts' needs over its frames' own widths, as far as the safe area lets them.
float target(const openrac_front_end& fe, int game) {
    const int page = mod_page_of(game);

    // A game page that shows no mod's page keeps the game's frames.
    if (page < 0) {
        return 1.0f;
    }

    const auto& need = needs(fe, page);
    const gaddr seqs = g_state.pages[static_cast<std::size_t>(game)].page + kSeqs;

    std::array<menu_fit::Frame, kFitSlots.size()> frames{};

    // Each fitted slot's frame as its seq (a 4-byte word a slot) has it; a seq never measured is 0.
    for (std::size_t i = 0; i < kFitSlots.size(); ++i) {
        const auto seq = GREF(std::int32_t, seqs + 4 * static_cast<gaddr>(kFitSlots[i]));

        // Only seqs within the measured table have a base.
        if (seq >= 0 && seq < static_cast<std::int32_t>(g_state.fit.bases.size())) {
            const Base& b = g_state.fit.bases[static_cast<std::size_t>(seq)];

            frames[i] = {b.width, b.centre, need[i]};
        }
    }

    return menu_fit::stretch(frames, kSafeLeft, kSafeRight);
}

// The frames of page `page`, settled, at stretch 1: each one's width learnt for its seq once the
// same two ticks running (the switch's flight over), where it is not the one known.
void learn(const openrac_front_end& fe, gaddr page) {
    // Each fitted slot of a shown page is measured; a null page has none.
    for (std::size_t i = 0; page != 0 && i < kFitSlots.size(); ++i) {
        Stretched& st = g_state.fit.slots[i];
        const gaddr moby = panel(fe, kFitSlots[i]);
        const gaddr frame = moby != 0 ? word(moby + kMobyFrame) : 0;
        const auto seq = GREF(std::int32_t, page + kSeqs + 4 * static_cast<gaddr>(kFitSlots[i]));

        // Only an unstretched frame playing the page's seq is measured; anything else starts over.
        if (frame == 0 || st.moby != 0 || seq < 0
            || seq >= static_cast<std::int32_t>(g_state.fit.bases.size())
            || GREF(std::uint8_t, moby + kMobySeq) != seq) {
            st.seen_seq = -1;
            continue;
        }

        const auto width = static_cast<float>(GREF(std::int32_t, frame + kFrameWidth));
        const auto x = static_cast<float>(GREF(std::int32_t, frame + kFrameX));
        Base& b = g_state.fit.bases[static_cast<std::size_t>(seq)];

        // A frame the same two ticks running is settled; one a pixel off the base is learnt.
        if (st.seen_seq == seq && st.seen_width == width && st.seen_x == x && width > 0.0f
            && (std::fabs(b.width - width) > 1.0f
                || std::fabs(b.centre - (x + width / 2.0f)) > 1.0f)) {
            log::verbose(
                "mod ui: seq {}'s frame is {} wide at {} (was known as {} at {})",
                seq,
                width,
                x + width / 2.0f,
                b.width,
                b.centre
            );
            b = {width, x + width / 2.0f};
        }

        st.seen_seq = seq;
        st.seen_width = width;
        st.seen_x = x;
    }
}

// A frame moby given rows and a place of its own, `by` times as wide about its frame's centre (as
// the corners its update put last tick, with what it had then, place it).
void stretch_moby(Stretched& st, float by) {
    const gaddr moby = st.moby;
    const gaddr frame = word(moby + kMobyFrame);
    float centre = 0.0f;

    // Without a frame from the last tick the moby stretches about its own place.
    if (frame != 0) {
        const float middle = (GREF(float, frame + kCornerFirst + kAcross)
                              + GREF(float, frame + kCornerOpposite + kAcross))
                             / 2.0f;
        centre = (middle - GREF(float, moby + kMobyPosition + kAcross)) / st.by;
    }

    GREF(float, moby + kMobyPosition + kAcross) = st.position_y - (by - 1.0f) * centre;

    // The three rows are 16-byte vectors; only their y is scaled.
    for (std::size_t r = 0; r < st.row_y.size(); ++r) {
        GREF(float, moby + kMobyRows + kAcross + 0x10 * static_cast<gaddr>(r)) = st.row_y[r] * by;
    }

    GREF(std::uint16_t, moby + kMobyMode) |= kOwnRows;
    st.by = by;
}

// A frame moby as the game made it again.
void release(Stretched& st) {
    const gaddr moby = st.moby;

    GREF(float, moby + kMobyPosition + kAcross) = st.position_y;

    // Each row gets its own y back (the rows are 16-byte vectors).
    for (std::size_t r = 0; r < st.row_y.size(); ++r) {
        GREF(float, moby + kMobyRows + kAcross + 0x10 * static_cast<gaddr>(r)) = st.row_y[r];
    }

    GREF(std::uint16_t, moby + kMobyMode) &= static_cast<std::uint16_t>(~kOwnRows);
    st.moby = 0;
    st.by = 1.0f;
}

// The title's, list's and footer's frame mobys at stretch `by` (1: the game's). One the menu made
// anew is not the one stretched: that one is gone.
void apply_stretch(const openrac_front_end& fe, float by) {
    // Each fitted slot's frame moby is stretched, given back or left.
    for (std::size_t i = 0; i < kFitSlots.size(); ++i) {
        Stretched& st = g_state.fit.slots[i];
        const gaddr moby = panel(fe, kFitSlots[i]);

        // A moby the menu made anew replaces the stretched one, which is gone and not given back.
        if (st.moby != 0 && st.moby != moby) {
            st.moby = 0;
            st.by = 1.0f;
        }

        // An empty slot has nothing to stretch.
        if (moby == 0) {
            continue;
        }

        // At stretch 1, within rounding, the moby goes back to the game.
        if (!(by > 1.0005f)) {
            // Only a stretched moby has its own y to put back.
            if (st.moby != 0) {
                release(st);
            }

            continue;
        }

        // A moby taken the first time has its own y and rows kept, to put back later.
        if (st.moby == 0) {
            // A moby whose row the game negates each update would fight the stretch: left alone.
            if ((GREF(std::uint16_t, moby + kMobyMode) & kRowFlipped) != 0) {
                continue;
            }

            st.moby = moby;
            st.position_y = GREF(float, moby + kMobyPosition + kAcross);

            // Each row's own y, from the 16-byte row vectors.
            for (std::size_t r = 0; r < st.row_y.size(); ++r) {
                st.row_y[r] =
                    GREF(float, moby + kMobyRows + kAcross + 0x10 * static_cast<gaddr>(r));
            }

            st.by = 1.0f;
        }

        stretch_moby(st, by);
    }
}

// Once a tick: the frames' own widths learnt, the stretch the page on the screen (or the switch
// running) gives them, and a footer that dropped to the small font while too narrow given its
// own again once it fits.
// NOLINTNEXTLINE(readability-function-size): fit_frames holds rac1's addresses; that logic is P3-02's
void fit_frames(const openrac_front_end& fe) {
    // A game without panel slots has no frames to fit.
    if (fe.panel_slots == 0) {
        return;
    }

    Fit& f = g_state.fit;
    const gaddr menu = fe.page_menu;
    const bool switching = GREF(std::int32_t, menu + kState) == kSwitching;

    // Frames are measured only while no switch moves them.
    if (!switching) {
        learn(fe, word(menu + kCurrent));
    }

    // During a switch the stretch goes from the old page's to the new one's, with the timer.
    if (switching) {
        // The switch's first tick fixes where the stretch goes from and to.
        if (!f.switching) {
            f.from = f.by;
            f.to = target(fe, game_page_of(word(menu + kNext)));
            f.game = -1;
            f.page = -1;
        }

        // The switch's tick, 1 to kSwitchTicks, as a part of the whole.
        const auto left = static_cast<float>(GREF(std::int32_t, menu + kTimer));
        const float done = std::clamp((kSwitchTicks - left + 1.0f) / kSwitchTicks, 0.0f, 1.0f);

        f.by = f.from + (f.to - f.from) * done;
    } else {
        const int game = game_page_of(word(menu + kCurrent));
        const int page = mod_page_of(game);

        // The game's own pages keep their frames.
        if (page < 0) {
            f.by = 1.0f;
            f.game = -1;
            f.page = -1;
        } else {
            // A page shown takes its own stretch; while it stays, it only grows.
            const float t = target(fe, game);

            // For OPENRAC_LOG=verbose: what the page's texts need and the stretch it takes.
            if (t != f.logged || game != f.game || page != f.page) {
                const auto& n = needs(fe, page);

                log::verbose(
                    "mod ui: page {} needs title {}, list {}, footer {}: stretch {}",
                    page,
                    n[0],
                    n[1],
                    n[2],
                    t
                );
                f.logged = t;
            }

            // The same page only grows; a new page takes its own stretch.
            f.goal = game == f.game && page == f.page ? std::max(f.goal, t) : t;
            f.game = game;
            f.page = page;
            f.by += (f.goal - f.by) * kEase;

            // Close to the goal, the stretch takes it and stops easing.
            if (std::fabs(f.goal - f.by) < 0.002f) {
                f.by = f.goal;
            }

            // The footer's large font back once its frame is wide enough (the game keeps the small
            // one once it took it).
            const GamePage& g = g_state.pages[static_cast<std::size_t>(game)];
            const gaddr moby = panel(fe, kFooterSlot);
            const gaddr frame = moby != 0 ? word(moby + kMobyFrame) : 0;
            const float need = needs(fe, page)[2];
            const std::uint32_t flags = word(g.footer + kListFlags);

            // The large font is back once the frame fits the footer; never under a question.
            if (frame != 0 && need > 0.0f && (flags & kSmallFont) != 0 && !g_state.asking
                && static_cast<float>(GREF(std::int32_t, frame + kFrameWidth)) >= need) {
                put_word(g.footer + kListFlags, flags & ~kSmallFont);
            }
        }
    }

    f.switching = switching;
    apply_stretch(fe, f.by);
}

// No page of a mod's any more (the menu gone, another program): the frames as the game made them
// where they are still the menu's, and nothing kept of the rest.
void unfit(const openrac_front_end& fe) {
    // A game without panel slots has no frames to give back.
    for (std::size_t i = 0; fe.panel_slots != 0 && i < kFitSlots.size(); ++i) {
        Stretched& st = g_state.fit.slots[i];

        // Only frames still the menu's own are given back; the others are gone.
        if (st.moby != 0 && st.moby == panel(fe, kFitSlots[i])) {
            release(st);
        }

        st = Stretched{};
    }

    g_state.fit.by = 1.0f;
    g_state.fit.switching = false;
    g_state.fit.game = -1;
    g_state.fit.page = -1;
}

// The centre of the frame of the moby in `slot` along the world's z (the screen's y), or false
// while it is not the row's `seq` settled.
bool row_middle(const openrac_front_end& fe, int slot, std::int32_t seq, float& middle) {
    const gaddr moby = panel(fe, slot);
    const gaddr frame = moby != 0 ? word(moby + kMobyFrame) : 0;

    // A row not on its own seq is in flight, so its frame is not where the row settles.
    if (frame == 0 || GREF(std::uint8_t, moby + kMobySeq) != seq) {
        return false;
    }

    middle = (GREF(float, frame + kCornerFirst + kUpward)
              + GREF(float, frame + kCornerOpposite + kUpward))
             / 2.0f;

    return true;
}

// A row's moby at its own z, where it was moved.
void lower(Raise& r, std::size_t row) {
    const gaddr moby = r.moby[row];

    // A moby the game moved since keeps where the game put it.
    if (GREF(float, moby + kMobyPosition + kUpward) == r.put_z[row]) {
        GREF(float, moby + kMobyPosition + kUpward) = r.own_z[row];
    }

    r.moby[row] = 0;
}

// Once a tick: the main menu's rows raised by the part of the height the main menu has on the
// screen (all of it while shown, along a switch to or from it as the frames fly, none on another
// page), each moby put back at its own z once it has none.
// NOLINTNEXTLINE(readability-function-size): raise_rows holds rac1's addresses; that logic is P3-02's
void raise_rows(const openrac_front_end& fe) {
    Raise& r = g_state.raise;
    const int rows = kGameRows + g_state.extra_rows;
    const gaddr menu = fe.page_menu;
    const bool switching = GREF(std::int32_t, menu + kState) == kSwitching;
    const bool main_menu = word(menu + kCurrent) == fe.main_page;

    // The game's first two rows' step, half of it per extra row: followed while the main menu's
    // rows fly in (both play the same flight, a step apart), so that the rows are raised from their
    // first showing, and kept once the main menu is settled.
    const bool coming = switching && word(menu + kNext) == fe.main_page;

    // The step is learnt once, from the first two rows while the main menu shows or flies in.
    if (!r.learnt && g_state.extra_rows > 0 && (main_menu || coming)) {
        float first = 0.0f;
        float second = 0.0f;

        // Both rows are measured only on their own seqs.
        if (row_middle(fe, kRowSlots[0], kRowSeqs[0], first)
            && row_middle(fe, kRowSlots[1], kRowSeqs[1], second)) {
            r.step = first - second;
            r.height = r.step * static_cast<float>(g_state.extra_rows) / 2.0f;
            r.learnt = main_menu && !switching;

            // Logged once, when the settled menu fixes the height.
            if (r.learnt) {
                log::verbose("mod ui: the main menu's rows raised by {}", r.height);
            }
        }
    }

    // The main menu shown raises the rows fully; another page, none.
    float goal = main_menu ? 1.0f : 0.0f;
    // The rows below the game's along a switch they follow (follow_switch): how far apart from
    // Options they are (1 at their rows, 0 merged into it), or out of sight.
    float apart = 1.0f;

    bool hidden =
        g_state.follow_page != 0 && !switching && !g_state.follow_out && !g_state.follow_seen;

    // During a switch the raise and the merge follow the switch's timer.
    if (switching) {
        const auto left = static_cast<float>(GREF(std::int32_t, menu + kTimer));
        const float ticks = kSwitchTicks - left + 1.0f;  // this one's included
        const float done = std::clamp(ticks / kSwitchTicks, 0.0f, 1.0f);

        // Away, they merge as the frames shrink and then go; back, they come out of Options at its
        // smallest and grow with it into their rows.
        apart = std::clamp(
            (g_state.follow_out ? kMergedAway - ticks : ticks - kMergedBack) / kPartTicks,
            0.0f,
            1.0f
        );
        // Away, the rows go once merged; back, they stay hidden until Options is at its smallest.
        hidden = g_state.follow_page != 0
                 && (g_state.follow_out ? ticks > kMergedAway : ticks < kMergedBack);
        const bool out = word(menu + kPrevious) == fe.main_page;

        // Into the main menu the raise grows with the switch; out of it, it shrinks; else it stays.
        if (coming == out) {
            goal = coming ? 1.0f : 0.0f;
        } else {
            goal = coming ? done : 1.0f - done;
        }

        r.by = goal;
    } else {
        r.by += (goal - r.by) * kEase;

        // Close to the goal, the raise takes it and stops easing.
        if (std::fabs(goal - r.by) < 0.002f) {
            r.by = goal;
        }
    }

    // Each of the main menu's rows is raised, hidden or put back.
    for (int i = 0; i < rows; ++i) {
        const auto row = static_cast<std::size_t>(i);
        const gaddr moby = panel(fe, kRowSlots[row]);

        // One the menu made anew is not the one moved: that one is gone.
        if (r.moby[row] != 0 && r.moby[row] != moby) {
            r.moby[row] = 0;
        }

        // An empty slot has nothing to move.
        if (moby == 0) {
            continue;
        }

        // A row below the game's out of sight: its moby put far below the screen (beyond what the
        // frames between ticks blend, so it neither slides away nor back).
        if (i >= kGameRows && hidden) {
            // The moby's own z is kept the first time, to put it back later.
            if (r.moby[row] == 0) {
                r.moby[row] = moby;
                r.own_z[row] = GREF(float, moby + kMobyPosition + kUpward);
            }

            r.put_z[row] = r.own_z[row] - kHiddenBelow;
            GREF(float, moby + kMobyPosition + kUpward) = r.put_z[row];
            continue;
        }

        // With no raise, a moved moby goes back to its own z.
        if (r.by == 0.0f || r.height == 0.0f) {
            // Only a moved moby has its own z to go back to.
            if (r.moby[row] != 0) {
                lower(r, row);
            }

            continue;
        }

        const float z = GREF(float, moby + kMobyPosition + kUpward);

        // New, or moved by the game since: its own z is where it is now.
        if (r.moby[row] == 0 || z != r.put_z[row]) {
            r.moby[row] = moby;
            r.own_z[row] = z;
        }

        r.put_z[row] = r.own_z[row] + r.height * r.by;

        // Flying Options' flight, `row - Options` steps below Options at the row and none merged.
        if (g_state.follow_page != 0 && switching && i >= kGameRows) {
            r.put_z[row] -= r.step * static_cast<float>(i - (kGameRows - 1)) * apart;
        }

        GREF(float, moby + kMobyPosition + kUpward) = r.put_z[row];
    }
}

// The menu gone: the rows' mobys put back where they are still the menu's.
void unraise(const openrac_front_end& fe) {
    Raise& r = g_state.raise;

    // A game without panel slots has no mobys moved.
    for (std::size_t row = 0; fe.panel_slots != 0 && row < kRowSlots.size(); ++row) {
        // Only mobys still the menu's own are put back; the others are gone.
        if (r.moby[row] != 0 && r.moby[row] == panel(fe, kRowSlots[row])) {
            lower(r, row);
        }

        r.moby[row] = 0;
    }

    r.by = 0.0f;
}

// Plays menu sound `sound` from the shown page's list moby.
void cue(const openrac_front_end& fe, int sound) {
    // The sound comes from the shown page's list moby; with no page shown there is none.
    if (g_state.game >= 0) {
        fe.menu_cue(
            sound, word(g_state.pages[static_cast<std::size_t>(g_state.game)].list + kMoby)
        );
    }
}

// Sends event `kind` to mod page `page`, with its item, value and question tag.
void send(int page, std::uint32_t kind, int item = -1, int value = 0, std::uint32_t tag = 0) {
    openrac_ui_event e{};

    e.kind = kind;
    e.item = item;
    e.value = value;
    e.tag = tag;
    mods::ui_send(page, e);
}

// The question on the page shown: the prompt box in the list's slot, the prompt's text the
// question (text()), the footer the answers.
void ask(const openrac_front_end& fe, const std::string& question, std::uint32_t tag) {
    const GamePage& g = g_state.pages[static_cast<std::size_t>(g_state.game)];
    // A newline is the game's (0x01).
    std::string text = options_menu::game_text(question);

    std::replace(text.begin(), text.end(), '\n', '\x01');
    // The question has the room of four texts (build).
    std::snprintf(
        static_cast<char*>(G(g_state.question)), std::size_t{kTextBytes} * 4, "%s", text.c_str()
    );
    g_state.asking = true;
    g_state.asked = question;
    g_state.tag = tag;
    g_state.kind = GREF(std::int32_t, fe.page_menu + kPromptKind);
    GREF(std::int32_t, fe.page_menu + kPromptKind) = 0;
    put_word(g_state.prompt + kMoby, word(g.list + kMoby));
    // The prompt box takes the list's slot while the question is open.
    put_word(g.page + kScreens + 4 * kListSlot, g_state.prompt);
    cue(fe, OPENRAC_UI_SOUND_OPEN);
}

// The question closed with `yes` or no: the list back in its slot, the page told.
void answer(const openrac_front_end& fe, bool yes) {
    // Only an open question has an answer.
    if (!g_state.asking) {
        return;
    }

    const GamePage& g = g_state.pages[static_cast<std::size_t>(g_state.game)];

    g_state.asking = false;
    GREF(std::int32_t, fe.page_menu + kPromptKind) = g_state.kind;
    put_word(g.page + kScreens + 4 * kListSlot, g.list);
    send(g_state.shown, OPENRAC_UI_ANSWER, -1, yes ? 1 : 0, g_state.tag);
}

// NOLINTEND(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast)

// Back a level, as the game's back button: the switch to the page's back (the main menu, or the
// first level under the second).
void go_back(const openrac_front_end& fe) {
    put_word(
        fe.page_menu + kNext,
        word(g_state.pages[static_cast<std::size_t>(g_state.game)].page + kBack)
    );
}

// The page shown opens mod page `page`: a level down from a first level, in place of the second
// level's, or back to the first level it is under.
void open(const openrac_front_end& fe, int page) {
    // A mod asking to go back is the back button.
    if (page == OPENRAC_UI_GO_BACK) {
        go_back(fe);
        return;
    }

    // The page already shown needs no switch.
    if (page == g_state.shown) {
        return;
    }

    const GamePage& second = g_state.pages[kSecondLevel];

    // From a first level, the second level opens a level down with the page.
    if (g_state.game != kSecondLevel) {
        g_state.second = page;
        put_word(second.page + kBack, g_state.pages[static_cast<std::size_t>(g_state.game)].page);
        put_word(second.list + kListScroll, 0);
        show(kSecondLevel, page);
        put_word(fe.page_menu + kNext, second.page);
        return;
    }

    // The first level the second is under: back to it.
    if (page == mod_page_of(game_page_of(word(second.page + kBack)))) {
        go_back(fe);
        return;
    }

    // Another in the second level's place: its content, the page-change sound.
    answer(fe, false);
    send(g_state.shown, OPENRAC_UI_HIDE);
    g_state.second = page;
    g_state.shown = page;
    put_word(second.list + kListScroll, 0);
    cue(fe, OPENRAC_UI_SOUND_PAGE);
    mods::ui_set_shown(page, false);
    send(page, OPENRAC_UI_SHOW);
}

// From the title's main menu, mod page `page` opened as its main-menu item's own: the switch to
// that item's page. Nothing for a page no item opens.
void open_main_item(const openrac_front_end& fe, int page) {
    // Looks through the rows under the game's for the item that opens `page`.
    for (int i = 0; i < g_state.extra_rows; ++i) {
        // The main-menu item that opens `page` switches to its own first-level page.
        if (mods::ui_main_item(i)->page == page) {
            put_word(fe.page_menu + kNext, g_state.pages[static_cast<std::size_t>(i)].page);
            return;
        }
    }
}

// The next item from the cursor that it takes, `by` 1 down or -1 up, round the ends; the cursor's
// own when there is none.
int step_cursor(const mods::UiPage& p, int by) {
    const int n = static_cast<int>(p.items.size());

    // The items after the cursor, wrapping round, until one takes the cursor.
    for (int k = 1; k < n; ++k) {
        const int i = ((p.cursor + by * k) % n + n) % n;

        // Lines of text and other items that do not take the cursor are passed over.
        if (mods::takes_cursor(p.items[static_cast<std::size_t>(i)])) {
            return i;
        }
    }

    return p.cursor;
}

// The buttons pressed this tick, with the directions repeated while held.
std::uint16_t take_pressed() {
    std::uint16_t pressed = g_state.pressed;

    g_state.pressed = 0;

    // A held direction repeats after kRepeatAfter ticks, then every kRepeatEvery.
    for (std::size_t d = 0; d < kDirections.size(); ++d) {
        const std::uint16_t b = kDirections[d];
        int& t = g_state.held_for[d];

        t = (g_state.held & b) != 0 ? t + 1 : 0;

        // Repeats come only after the first wait, then at each step.
        if (t > kRepeatAfter && (t - kRepeatAfter) % kRepeatEvery == 0) {
            pressed |= b;
        }
    }

    return pressed;
}

// A choice stepped by `by`: shown at once, the page told, the toggle's sound.
void step_choice(const openrac_front_end& fe, const mods::UiItem& item, int index, int by) {
    // A disabled choice does not change; the denied sound says so.
    if ((item.flags & OPENRAC_UI_DISABLED) != 0) {
        cue(fe, OPENRAC_UI_SOUND_DENIED);
        return;
    }

    const int n = static_cast<int>(item.choices.size());
    // The value wraps round the choices both ways.
    const int value = ((static_cast<int>(item.choice) + by) % n + n) % n;

    mods::ui_set_choice(g_state.shown, index, static_cast<std::uint32_t>(value));
    cue(fe, OPENRAC_UI_SOUND_SELECT);
    send(g_state.shown, OPENRAC_UI_CHANGE, index, value);
}

// The tick's buttons while a question is open: Cross is yes and Triangle no, and nothing else.
void question_input(const openrac_front_end& fe, std::uint16_t pressed) {
    // Only the answers close the question.
    if ((pressed & (kCross | kTriangle)) != 0) {
        const bool yes = (pressed & kCross) != 0;

        // No sounds as a page change, as Triangle's back does.
        cue(fe, yes ? OPENRAC_UI_SOUND_SELECT : OPENRAC_UI_SOUND_PAGE);
        answer(fe, yes);
    }
}

// Up and Down on page `p`: the cursor moved to the next item that takes it, with its sound.
void cursor_input(const openrac_front_end& fe, const mods::UiPage& p, std::uint16_t pressed) {
    // Only Up or Down on a page with items moves the cursor.
    if ((pressed & (kUp | kDown)) != 0 && !p.items.empty()) {
        const int to = step_cursor(p, (pressed & kUp) != 0 ? -1 : 1);

        // The sound plays only when the cursor moved.
        if (to != p.cursor) {
            mods::ui_set_cursor(g_state.shown, to);
            cue(fe, OPENRAC_UI_SOUND_CURSOR);
        }
    }
}

// The item under page `p`'s cursor: Left, Right and Cross step a choice; Cross chooses a button.
void item_input(const openrac_front_end& fe, const mods::UiPage& p, std::uint16_t pressed) {
    const int at = p.cursor;

    // A cursor off the items points at none.
    const mods::UiItem* item = at >= 0 && at < static_cast<int>(p.items.size())
                                   ? &p.items[static_cast<std::size_t>(at)]
                                   : nullptr;

    // On a choice, Left, Right and Cross step it; Cross on a button chooses it.
    if (item != nullptr && item->kind == OPENRAC_UI_CHOICE
        && (pressed & (kLeft | kRight | kCross)) != 0) {
        step_choice(fe, *item, at, (pressed & kLeft) != 0 ? -1 : 1);
    } else if (item != nullptr && item->kind == OPENRAC_UI_BUTTON && (pressed & kCross) != 0) {
        // A disabled button gives the denied sound and tells the page nothing.
        const bool disabled = (item->flags & OPENRAC_UI_DISABLED) != 0;

        cue(fe, disabled ? OPENRAC_UI_SOUND_DENIED : OPENRAC_UI_SOUND_SELECT);

        // Only an enabled button is chosen.
        if (!disabled) {
            send(g_state.shown, OPENRAC_UI_CHOOSE, at);
        }
    }
}

// The tick's buttons on the page shown: the question's answer, or the cursor, a choice, Cross on
// an item, Triangle.
void input(const openrac_front_end& fe) {
    const std::uint16_t pressed = take_pressed();

    // A question open takes Cross as yes and Triangle as no, and nothing else.
    if (g_state.asking) {
        question_input(fe, pressed);
        return;
    }

    const mods::UiPage* p = mods::ui_page(g_state.shown);

    // A page the mod has not made takes no input.
    if (p == nullptr) {
        return;
    }

    cursor_input(fe, *p, pressed);
    item_input(fe, *p, pressed);

    // Triangle goes back a level, or tells a page that handles its own back.
    if ((pressed & kTriangle) != 0) {
        // A page made with OPENRAC_UI_OWN_BACK is told; any other goes back as the game's pages do.
        if ((p->flags & OPENRAC_UI_OWN_BACK) != 0) {
            send(g_state.shown, OPENRAC_UI_BACK);
        } else {
            go_back(fe);
        }
    }
}

// What the mods asked for during the tick's events.
void apply(const openrac_front_end& fe) {
    const mods::UiRequests r = mods::take_ui_requests();

    // Each sound a mod asked for plays.
    for (const int sound : r.sounds) {
        cue(fe, sound);
    }

    // A question opens only on the page that asked, and only one at a time.
    if (r.confirm && r.confirm_page == g_state.shown && !g_state.asking) {
        ask(fe, r.question, r.tag);
    }

    // A page a mod opened replaces or goes back from the one shown.
    if (r.open) {
        open(fe, r.page);
    }
}

// The page on the screen changed to game page `game`: the last one told it left (its question
// closed with no), the new one that it came.
void change_page(const openrac_front_end& fe, int game) {
    // The page leaving is told, its question closed with no; buttons held stay from the game.
    if (g_state.shown >= 0) {
        answer(fe, false);
        send(g_state.shown, OPENRAC_UI_HIDE);
        g_state.swallow = g_state.held;
    }

    g_state.game = game;
    g_state.shown = mod_page_of(game);
    g_state.pressed = 0;
    g_state.held_for.fill(0);

    // A mod page coming is told it shows.
    if (g_state.shown >= 0) {
        mods::ui_set_shown(g_state.shown, false);
        send(g_state.shown, OPENRAC_UI_SHOW);
    }
}

// The pause menu's pages of the mods' items (openrac_api.ui_pause_item). In a level the pause
// menu's Options page gets an item per mod's after Video (options_menu.cpp makes them with the
// Options items of each level program), each opening a copy of the game's Camera page: its title
// box and its list of rows, each a label and a value (pause_rows.h). The game draws them and moves
// their cursor, with its own sounds; Triangle is the game's (back to Options) but on a page made
// with OPENRAC_UI_OWN_BACK and while a question is open, where the port takes it. What the rows say
// is put each tick from the mod's page, a window of kPauseRowsShown of its items moving with the
// cursor; a question is the title and two rows, Yes and No.
namespace pause {

constexpr int kRows = options_menu::kPauseRowsShown;
// The texts' ids, past the main menu pages' (kTextFirst + kTexts) and below the port's Exit's
// (0x7D80, exit_menu.cpp): the items' labels, the page's title, its rows' labels, then their
// values.
constexpr int kItemText = 0x7D00;
constexpr int kTitleText = kItemText + OPENRAC_UI_PAUSE_ITEMS_MAX;
constexpr int kRowText = kTitleText + 1;
constexpr int kAllTexts = kRowText + 2 * kRows - kItemText;
static_assert(kTextFirst + kTexts <= kItemText && kItemText + kAllTexts <= 0x7D80);
// The row widget's list: its cursor (its rows at +0x34); a row's bytes and its int's value at rest.
constexpr gaddr kCursorAt = 0x38;
constexpr gaddr kRowBytes = 0x18;
constexpr std::int32_t kAtRest = 1;

// The pause page's state, on the game's thread (assumed).
struct State {
    // The texts' room in game memory: kAllTexts of kTextBytes.
    gaddr texts = 0;
    int item = -1;   // the pause item whose page is current, -1 none
    int shown = -1;  // the mod's page on it (its own, or one ui_open put there)
    int top = 0;     // the item in the first row
    // A question is open, with its tag and its text.
    bool asking = false;
    std::uint32_t tag = 0;
    std::string question;
    std::uint16_t taken = 0;    // Triangle pressed while the port has it
    std::uint16_t swallow = 0;  // held as the port let go of it
    bool takes_back = false;    // the port has Triangle now
    std::string logged;         // what the rows showed when last logged
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the pause pages' free functions carry no state pointer (11.4)

// The one pause state; see State.
State g_pause;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// NOLINTBEGIN(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast): GREF and G, guest.h's C macros, cast through void*

// Returns where pause text `id`'s string is kept in game memory.
gaddr text_at(int id) {
    return g_pause.texts + kTextBytes * static_cast<gaddr>(id - kItemText);
}

// Writes `utf8`, as the game shows it, into pause text `id`'s room.
void put(int id, const std::string& utf8) {
    std::snprintf(static_cast<char*>(G(text_at(id))), kTextBytes, "%s", game_line(utf8).c_str());
}

// Sends event `kind` to the mod page on the pause page, with its item, value and tag.
void tell(std::uint32_t kind, int item = -1, int value = 0, std::uint32_t tag = 0) {
    openrac_ui_event e{};

    e.kind = kind;
    e.item = item;
    e.value = value;
    e.tag = tag;
    mods::ui_send(g_pause.shown, e);
}

// Closes the question with `yes` or no and tells the page; nothing without a question.
void answer(bool yes) {
    // Only an open question has an answer.
    if (!g_pause.asking) {
        return;
    }

    g_pause.asking = false;
    tell(OPENRAC_UI_ANSWER, -1, yes ? 1 : 0, g_pause.tag);
}

// The page current changed to pause item `item`'s (-1 none): the last told it left, the new one
// that it came.
void change(int item) {
    // The page leaving is told, its question closed with no.
    if (g_pause.shown >= 0) {
        answer(false);
        tell(OPENRAC_UI_HIDE);
    }

    g_pause.item = item;
    g_pause.shown = -1;
    g_pause.top = 0;
    g_pause.taken = 0;

    // A pause item a mod made opens its page with the cursor on the first row.
    if (const mods::UiPauseItem* it = mods::ui_pause_item(item); it != nullptr) {
        g_pause.shown = it->page;
        put_word(options_menu::pause_rows(item).list + kCursorAt, 0);
        mods::ui_set_shown(g_pause.shown, false);
        tell(OPENRAC_UI_SHOW);
    }
}

// What the rows show of `page` now, from its item `top`: the lines, as many as there are.
std::vector<PauseRow> lines(const mods::UiPage& page) {
    // A question's rows are its two answers.
    if (g_pause.asking) {
        return {{"Yes", ""}, {"No", ""}};
    }

    std::vector<PauseRow> out;

    out.reserve(page.items.size());

    // Each item is a row: its label and its value.
    for (const mods::UiItem& item : page.items) {
        out.push_back(
            pause_row(item.kind == OPENRAC_UI_CHOICE, item.label, item.choices, item.choice)
        );
    }

    return out;
}

// The rows of `rows` showing `page` from g_pause.top.
void fill(const options_menu::PauseRows& rows, const mods::UiPage& page) {
    const std::vector<PauseRow> all = lines(page);

    // A question's title is the question.
    put(kTitleText, g_pause.asking ? g_pause.question : page.title);
    const int count =
        std::clamp(static_cast<int>(all.size()) - g_pause.top, 1, kRows);  // one at least

    // The page on the screen is what the mods read (a question's rows are its two answers); one of
    // them may draw its rows in the game's place, whose texts are then empty.
    bool drawn_by_mod = mods::menu_rows::taken(OPENRAC_MENU_PAGES);

    // The page a switch goes to is filled before it is the one shown.
    if (g_pause.shown >= 0) {
        mods::menu_rows::Shown shown =
            shown_rows(page, g_pause.top, kRows, g_pause.asking ? &g_pause.question : nullptr);

        // The answers, under the page's own cursor.
        for (int i = 0; g_pause.asking && i < static_cast<int>(all.size()); ++i) {
            const bool under_cursor = i == GREF(std::int32_t, rows.list + kCursorAt);
            mods::menu_rows::Row row;

            row.item = i;
            row.label = all[static_cast<std::size_t>(i)].label;
            row.kind = OPENRAC_MENU_ROW_BUTTON;
            row.flags = under_cursor ? OPENRAC_MENU_ROW_SELECTED : 0u;
            shown.rows.push_back(std::move(row));
            shown.total = static_cast<int>(all.size());
        }

        drawn_by_mod = mods::menu_rows::publish(OPENRAC_MENU_PAGES, std::move(shown));
    }

    // Each row gets its label and value; the rows past the count end the list.
    for (int i = 0; i < kRows; ++i) {
        const gaddr row = rows.rows + kRowBytes * static_cast<gaddr>(i);
        const std::size_t at = static_cast<std::size_t>(g_pause.top) + static_cast<std::size_t>(i);

        GREF(std::int32_t, row) = i < count ? kRowText + i : 0;  // a 0 label ends the rows
        // Rows past the items are blank.
        const bool blank = drawn_by_mod || at >= all.size();

        put(kRowText + i, blank ? "" : all[at].label);
        put(kRowText + kRows + i, blank ? "" : all[at].value);
    }

    // The title box's text id is its word at +0x34, as a label's (kLabelText).
    GREF(std::int32_t, rows.title + 0x34) = kTitleText;
    // What the page shows, logged (verbose) each time it changes.
    std::string shown = g_pause.asking ? g_pause.question : page.title;

    // Each row shown goes into the logged line.
    for (int i = 0; i < count; ++i) {
        const std::size_t at = static_cast<std::size_t>(g_pause.top) + static_cast<std::size_t>(i);

        // A page with no items still has one row, which adds nothing.
        if (at < all.size()) {
            // A row without a value logs its label alone.
            shown += " | " + all[at].label + (all[at].value.empty() ? "" : ": " + all[at].value);
        }
    }

    // Logged only when it changes, so the log does not fill each tick.
    if (shown != g_pause.logged) {
        g_pause.logged = shown;
        log::verbose("mod ui: pause page {}", shown);
    }
}

// Steps choice `index` of `page` by `by` and tells the page; nothing for another kind of item or a
// disabled one.
void step(const mods::UiPage& page, int index, int by) {
    const mods::UiItem& item = page.items[static_cast<std::size_t>(index)];

    // Only an enabled choice with values steps.
    if (item.kind != OPENRAC_UI_CHOICE || item.choices.empty()
        || (item.flags & OPENRAC_UI_DISABLED) != 0) {
        return;
    }

    const int n = static_cast<int>(item.choices.size());
    // The value wraps round the choices both ways.
    const int value = ((static_cast<int>(item.choice) + by) % n + n) % n;

    mods::ui_set_choice(g_pause.shown, index, static_cast<std::uint32_t>(value));
    tell(OPENRAC_UI_CHANGE, index, value);
}

// The tick's input on the page: a row the widget stepped (Cross), Left and Right, Triangle when the
// port has it; the cursor's window.
// NOLINTNEXTLINE(readability-function-size): pause::input holds rac1's addresses; that logic is P3-02's
void input(const openrac_front_end& fe, const options_menu::PauseRows& rows) {
    const mods::UiPage* page = mods::ui_page(g_pause.shown);

    // A page the mod has not made takes no input.
    if (page == nullptr) {
        return;
    }

    int crossed = -1;

    // The widget steps a row's int (4 bytes a row) off its rest when the row is pressed.
    for (int i = 0; i < kRows; ++i) {
        std::int32_t& v = GREF(std::int32_t, rows.values + 4 * static_cast<gaddr>(i));

        // A row off its rest was pressed this tick; it goes back to rest for the next.
        if (v != kAtRest) {
            crossed = g_pause.top + i;
            v = kAtRest;
        }
    }

    const std::uint16_t taken = std::exchange(g_pause.taken, 0);
    // A question has two rows, Yes and No.
    const int count = g_pause.asking ? 2 : static_cast<int>(page->items.size());
    std::int32_t& cursor = GREF(std::int32_t, rows.list + kCursorAt);

    cursor = std::clamp(cursor, 0, std::max(std::min(count - g_pause.top, kRows) - 1, 0));
    // What the player pressed: the widget also steps a row on the stick pushed up or down onto it,
    // which the game makes Left or Right too (options_menu::row_press). Only Cross answers a
    // question or chooses a button; Left steps a choice back.
    using options_menu::RowPress;
    const RowPress press = options_menu::row_press(fe.pad);

    // A question takes Cross on a row or Triangle, and nothing else.
    if (g_pause.asking) {
        // Cross on Yes is yes; Cross on No, or Triangle, is no.
        if ((crossed >= 0 && press == RowPress::Cross) || (taken & kTriangle) != 0) {
            answer(crossed == 0 && (taken & kTriangle) == 0);
            g_pause.top = 0;
            cursor = 0;
        }

        return;
    }

    const int at = g_pause.top + cursor;
    // Left steps a choice back; Right and Cross step it on.
    const int by = press == RowPress::Left ? -1 : 1;

    // A pressed row acts on its item; with none, Left and Right step the item under the cursor.
    if (crossed >= 0 && crossed < count && press != RowPress::None) {
        const mods::UiItem& item = page->items[static_cast<std::size_t>(crossed)];

        // A row that is not a button steps; an enabled button is chosen on Cross.
        if (item.kind != OPENRAC_UI_BUTTON) {
            step(*page, crossed, by);
        } else if (press == RowPress::Cross && (item.flags & OPENRAC_UI_DISABLED) == 0) {
            // Only Cross chooses, and not a disabled button.
            tell(OPENRAC_UI_CHOOSE, crossed);
        }
    } else if (crossed < 0 && (press == RowPress::Left || press == RowPress::Right) && at < count) {
        // Left and Right with no row pressed step the item under the cursor.
        step(*page, at, by);
    }

    // Triangle comes here only while the port has it: the page handles its own back.
    if ((taken & kTriangle) != 0) {
        tell(OPENRAC_UI_BACK);
    }

    pause_scroll(g_pause.top, cursor, count, kRows);
    mods::ui_set_cursor(g_pause.shown, g_pause.top + cursor);
}

// What the mod asked for during the tick's events: a question, a page in this one's place, back.
void apply(gaddr menu, const options_menu::PauseRows& rows) {
    const mods::UiRequests r = mods::take_ui_requests();

    // A question opens only on the page that asked, and only one at a time.
    if (r.confirm && r.confirm_page == g_pause.shown && !g_pause.asking) {
        g_pause.asking = true;
        g_pause.tag = r.tag;
        g_pause.question = r.question;
        g_pause.top = 0;
        put_word(rows.list + kCursorAt, 1);  // on No
    }

    // No page asked for leaves the one shown.
    if (!r.open) {
        return;
    }

    // Back is the game's switch to the page's back, Options.
    if (r.page == OPENRAC_UI_GO_BACK) {
        put_word(menu + kNext, word(rows.page + kBack));
    } else if (r.page != g_pause.shown) {
        // Another page takes this one's place; the page already shown needs nothing.
        answer(false);
        tell(OPENRAC_UI_HIDE);
        g_pause.shown = r.page;
        g_pause.top = 0;
        put_word(rows.list + kCursorAt, 0);
        mods::ui_set_shown(g_pause.shown, false);
        tell(OPENRAC_UI_SHOW);
    }
}

// Closes the page shown and gives Triangle back, as no mod's pause page is current.
void reset() {
    // Only a page shown has anyone to tell that it left.
    if (g_pause.shown >= 0) {
        change(-1);
    }

    g_pause.item = -1;
    g_pause.takes_back = false;
}

// Once a tick in a level: the page current, the mod's page on it, its input and events.
// NOLINTNEXTLINE(readability-function-size): pause::update holds rac1's addresses; that logic is P3-02's
void update(const openrac_front_end& fe) {
    const int count = std::min(mods::ui_pause_item_count(), OPENRAC_UI_PAUSE_ITEMS_MAX);
    // A menu over the level (the pause menu, the game's dialogs); its pages stay in memory after
    // it.
    std::int32_t level = -1;
    const openrac_game_play* play = openrac_game_play_host;

    // With no pause item, no host, or no menu over the level, no mod's pause page is current.
    if (count == 0 || play == nullptr || play->phase(&level) != OPENRAC_GAME_PHASE_MENU) {
        reset();
        return;
    }

    // The texts' room is made the first time a level's menu needs it.
    if (g_pause.texts == 0) {
        g_pause.texts = openrac_guest_static(kTextBytes * kAllTexts);
        std::memset(G(g_pause.texts), 0, std::size_t{kTextBytes} * kAllTexts);
    }

    // The items' labels are put each tick, as a mod may change them.
    for (int i = 0; i < count; ++i) {
        put(kItemText + i, mods::ui_pause_item(i)->label);
    }

    const gaddr menu = OPENRAC_DATA(fe.page_menu);
    const gaddr current = word(menu + kCurrent);
    const gaddr next = word(menu + kNext);
    int item = -1;
    int coming = -1;

    // The pause item whose page is current, and the one a switch is going to.
    for (int i = 0; i < count; ++i) {
        const gaddr page = options_menu::pause_rows(i).page;

        item = page != 0 && page == current ? i : item;
        coming = page != 0 && page == next ? i : coming;
    }

    // A new current item closes the page shown and opens its own.
    if (item != g_pause.item) {
        change(item);
    }

    // With no mod's page current the port has no Triangle, and the mods' asks are dropped.
    if (g_pause.shown < 0) {
        g_pause.takes_back = false;
        mods::ui_set_shown(-1, false);
        mods::take_ui_requests();

        // A switch to a mod's page: its first rows ready before it shows.
        if (const mods::UiPauseItem* it = mods::ui_pause_item(coming); it != nullptr) {
            // A page the mod has not made has no rows to fill.
            if (const mods::UiPage* page = mods::ui_page(it->page); page != nullptr) {
                g_pause.top = 0;
                fill(options_menu::pause_rows(coming), *page);
            }
        }

        return;
    }

    const options_menu::PauseRows rows = options_menu::pause_rows(g_pause.item);

    mods::ui_set_shown(g_pause.shown, g_pause.asking);
    input(fe, rows);
    tell(OPENRAC_UI_FRAME);
    apply(menu, rows);
    mods::ui_set_shown(g_pause.shown, g_pause.asking);

    // A page the mod has not made has nothing to show.
    if (const mods::UiPage* page = mods::ui_page(g_pause.shown); page != nullptr) {
        fill(rows, *page);
        g_pause.takes_back = g_pause.asking || (page->flags & OPENRAC_UI_OWN_BACK) != 0;
    }
}

// NOLINTEND(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast)

}  // namespace pause

// The mods' pages in a game whose host C draws them (game_host.h, openrac_mod_pages_host; rac2's
// host/mod_pages.c): the game puts the items in its menus and says which item's page is on the
// screen; here is what the page shows, its cursor, a question, the events and what the mods ask.
// As in Ratchet & Clank, an item's page is the first level and a page it opens the second, which
// ui_open replaces or goes back from; the pad is the port's while a page is shown (filter_pad).
namespace hosted {

// The rows a list's Left and Right step: a screen of Going Commando's (RAC2_PAGE_SHOWN).
constexpr int kListScreen = 7;

// The Specials row's label and its list's title when several mods have an item there.
constexpr const char* kSpecialsList = "Mods";

// The hosted pages' state, on the game's thread (assumed).
struct State {
    int item = -1;    // the host's item on the screen (its shown()), -1 none
    int first = -1;   // that item's page
    int second = -1;  // a page opened from it, -1 none
    // The Specials row's list of the mods' items is on the screen, and the item its cursor is on.
    bool choosing = false;
    int choice = 0;
    // A question is open, with its tag and its text.
    bool asking = false;
    std::uint32_t tag = 0;
    std::string question;
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the hosted pages' free functions carry no state pointer (11.4)

// The one hosted state; see State.
State g_hosted;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Whether host item `item` opens the list of the mods' Specials items: the Specials row has one
// page to show, so several items are first listed for the player to pick from.
bool has_chooser(int item) {
    return item >= OPENRAC_MOD_PAGES_SPECIALS && mods::ui_specials_item_count() > 1;
}

// Returns the mod page host item `item` opens, or -1 for none.
int item_page(int item) {
    // The Specials row opens its only item's page; with several the list comes first.
    if (item >= OPENRAC_MOD_PAGES_SPECIALS) {
        const mods::UiPauseItem* p = has_chooser(item) ? nullptr : mods::ui_specials_item(0);

        return p != nullptr ? p->page : -1;
    }

    // The host numbers pause items from OPENRAC_MOD_PAGES_PAUSE on, main-menu items below it.
    if (item >= OPENRAC_MOD_PAGES_PAUSE) {
        const mods::UiPauseItem* p = mods::ui_pause_item(item - OPENRAC_MOD_PAGES_PAUSE);

        // A pause item no mod made has no page.
        return p != nullptr ? p->page : -1;
    }

    const mods::UiMainItem* m = mods::ui_main_item(item);

    // A main-menu item no mod made has no page.
    return m != nullptr ? m->page : -1;
}

// Returns the page on the screen: the second level's when one is open, else the item's own.
int shown_page() {
    return g_hosted.second >= 0 ? g_hosted.second : g_hosted.first;
}

// Sends event `kind` to the page on the screen.
void tell(std::uint32_t kind, int item = -1, int value = 0, std::uint32_t tag = 0) {
    send(shown_page(), kind, item, value, tag);
}

// Plays menu sound `sound` through the host.
void cue(const openrac_mod_pages_host& host, int sound) {
    // The host's sound call is optional.
    if (host.sound != nullptr) {
        host.sound(sound);
    }
}

// The question closed with `yes` or no, the page told.
void answer(bool yes) {
    // Only an open question has an answer.
    if (g_hosted.asking) {
        g_hosted.asking = false;
        tell(OPENRAC_UI_ANSWER, -1, yes ? 1 : 0, g_hosted.tag);
    }
}

// The page on the screen changes to `page` (-1 none): the last told it left, the new that it came.
void change(int page) {
    // The page leaving is told, its question closed with no; buttons held stay from the game.
    if (shown_page() >= 0) {
        answer(false);
        tell(OPENRAC_UI_HIDE);
        g_state.swallow = g_state.held;
    }

    g_state.pressed = 0;
    g_state.held_for.fill(0);
    g_state.shown = page;

    // A mod page coming is told it shows.
    if (page >= 0) {
        mods::ui_set_shown(page, false);
        send(page, OPENRAC_UI_SHOW);
    }
}

// Back a level: from the second level to its first, from the first to the game's page.
void go_back(const openrac_mod_pages_host& host) {
    // From the second level, back to the first level's page, with the page sound.
    if (g_hosted.second >= 0) {
        const int first = g_hosted.first;

        change(-1);
        g_hosted.second = -1;
        change(first);
        cue(host, OPENRAC_UI_SOUND_PAGE);
        return;
    }

    // From a page picked in the Specials list, back to the list.
    if (g_hosted.first >= 0 && has_chooser(g_hosted.item)) {
        change(-1);
        g_hosted.first = -1;
        g_hosted.choosing = true;
        cue(host, OPENRAC_UI_SOUND_PAGE);
        return;
    }

    // From the first level the host goes back to its own page, when it has the call.
    if (host.go_back != nullptr) {
        host.go_back();
    }
}

// Opens mod page `page` in the second level's place, or goes back to the first level or out.
void open(const openrac_mod_pages_host& host, int page) {
    // A mod asking to go back is the back button.
    if (page == OPENRAC_UI_GO_BACK) {
        go_back(host);
        return;
    }

    // The page already shown needs no change.
    if (page == shown_page()) {
        return;
    }

    change(-1);
    // Opening the item's own page is going back to the first level.
    g_hosted.second = page == g_hosted.first ? -1 : page;
    change(shown_page());
    cue(host, OPENRAC_UI_SOUND_PAGE);
}

// Steps choice `index` by `by`, tells the page and plays the toggle's sound; a disabled or empty
// choice gets the denied sound.
void step_choice(const openrac_mod_pages_host& host, const mods::UiItem& item, int index, int by) {
    // A disabled or empty choice does not change; the denied sound says so.
    if ((item.flags & OPENRAC_UI_DISABLED) != 0 || item.choices.empty()) {
        cue(host, OPENRAC_UI_SOUND_DENIED);
        return;
    }

    const int n = static_cast<int>(item.choices.size());
    // The value wraps round the choices both ways.
    const int value = ((static_cast<int>(item.choice) + by) % n + n) % n;

    mods::ui_set_choice(shown_page(), index, static_cast<std::uint32_t>(value));
    cue(host, OPENRAC_UI_SOUND_SELECT);
    tell(OPENRAC_UI_CHANGE, index, value);
}

// The tick's buttons while a question is open: Cross is yes and Triangle no, and nothing else.
void question_input(const openrac_mod_pages_host& host, std::uint16_t pressed) {
    // Only the answers close the question.
    if ((pressed & (kCross | kTriangle)) != 0) {
        const bool yes = (pressed & kCross) != 0;

        // No sounds as a page change, as Triangle's back does.
        cue(host, yes ? OPENRAC_UI_SOUND_SELECT : OPENRAC_UI_SOUND_PAGE);
        answer(yes);
    }
}

// Up and Down on mod page `page` (`p`): the cursor moved to the next item that takes it, with its
// sound.
void cursor_input(
    const openrac_mod_pages_host& host, int page, const mods::UiPage& p, std::uint16_t pressed
) {
    // Only Up or Down on a page with items moves the cursor.
    if ((pressed & (kUp | kDown)) != 0 && !p.items.empty()) {
        const int to = step_cursor(p, (pressed & kUp) != 0 ? -1 : 1);

        // The sound plays only when the cursor moved.
        if (to != p.cursor) {
            mods::ui_set_cursor(page, to);
            cue(host, OPENRAC_UI_SOUND_CURSOR);
        }
    }
}

// The item under page `p`'s cursor: Left, Right and Cross step a choice; Cross chooses a button.
void item_input(const openrac_mod_pages_host& host, const mods::UiPage& p, std::uint16_t pressed) {
    const int at = p.cursor;

    // A cursor off the items points at none.
    const mods::UiItem* item = at >= 0 && at < static_cast<int>(p.items.size())
                                   ? &p.items[static_cast<std::size_t>(at)]
                                   : nullptr;

    // On a choice, Left, Right and Cross step it; Cross on a button chooses it.
    if (item != nullptr && item->kind == OPENRAC_UI_CHOICE
        && (pressed & (kLeft | kRight | kCross)) != 0) {
        step_choice(host, *item, at, (pressed & kLeft) != 0 ? -1 : 1);
    } else if (item != nullptr && item->kind == OPENRAC_UI_BUTTON && (pressed & kCross) != 0) {
        // A disabled button gives the denied sound and tells the page nothing.
        const bool disabled = (item->flags & OPENRAC_UI_DISABLED) != 0;

        cue(host, disabled ? OPENRAC_UI_SOUND_DENIED : OPENRAC_UI_SOUND_SELECT);

        // Only an enabled button is chosen.
        if (!disabled) {
            tell(OPENRAC_UI_CHOOSE, at);
        }
    }
}

// A read-only list wraps by row and pages by screen, without activating its rows.
void list_input(
    const openrac_mod_pages_host& host, int page, const mods::UiPage& p, std::uint16_t pressed
) {
    const int n = static_cast<int>(p.items.size());
    int to = p.cursor;

    // Row movement wraps so the whole log remains reachable in either direction.
    if (n > 0 && (pressed & (kUp | kDown)) != 0) {
        to = ((p.cursor + ((pressed & kUp) != 0 ? -1 : 1)) % n + n) % n;
    } else if (n > 0 && (pressed & (kLeft | kRight)) != 0) {
        // Screen movement stops at the first and last rows.
        to = std::clamp(p.cursor + ((pressed & kLeft) != 0 ? -kListScreen : kListScreen), 0, n - 1);
    }

    // Only a changed selection plays the cursor cue.
    if (to != p.cursor) {
        mods::ui_set_cursor(page, to);
        cue(host, OPENRAC_UI_SOUND_CURSOR);
    }
}

// The tick's buttons: the question's answer, or the cursor, a choice, Cross on an item, Triangle.
void input(const openrac_mod_pages_host& host) {
    const std::uint16_t pressed = take_pressed();

    // A question open takes Cross as yes and Triangle as no, and nothing else.
    if (g_hosted.asking) {
        question_input(host, pressed);
        return;
    }

    const int page = shown_page();
    const mods::UiPage* p = mods::ui_page(page);

    // A page the mod has not made takes no input.
    if (p == nullptr) {
        return;
    }

    // Read-only lists scroll; interactive pages move their cursor and activate controls.
    if ((p->flags & OPENRAC_UI_LIST) != 0) {
        list_input(host, page, *p, pressed);
    } else {
        cursor_input(host, page, *p, pressed);
        item_input(host, *p, pressed);
    }

    // Triangle goes back a level, or tells a page that handles its own back.
    if ((pressed & kTriangle) != 0) {
        // A page made with OPENRAC_UI_OWN_BACK is told; any other goes back as the game's pages do.
        if ((p->flags & OPENRAC_UI_OWN_BACK) != 0) {
            tell(OPENRAC_UI_BACK);
        } else {
            cue(host, OPENRAC_UI_SOUND_PAGE);
            go_back(host);
        }
    }
}

// The tick's buttons on the Specials list: Up and Down move round its items, Cross opens the
// item's page, Triangle goes back to the game's Specials page.
void chooser_input(const openrac_mod_pages_host& host) {
    const std::uint16_t pressed = take_pressed();
    const int n = mods::ui_specials_item_count();

    // The cursor wraps round the items both ways.
    if ((pressed & (kUp | kDown)) != 0) {
        g_hosted.choice = ((g_hosted.choice + ((pressed & kUp) != 0 ? -1 : 1)) % n + n) % n;
        cue(host, OPENRAC_UI_SOUND_CURSOR);
    }

    // Cross opens the item's page as the list's first level.
    if (const mods::UiPauseItem* item = mods::ui_specials_item(g_hosted.choice);
        (pressed & kCross) != 0 && item != nullptr) {
        g_hosted.choosing = false;
        g_hosted.first = item->page;
        change(item->page);
        cue(host, OPENRAC_UI_SOUND_SELECT);
        return;
    }

    // Triangle leaves the list for the host's own page, when it has the call.
    if ((pressed & kTriangle) != 0 && host.go_back != nullptr) {
        cue(host, OPENRAC_UI_SOUND_PAGE);
        host.go_back();
    }
}

// Carries out what the mods asked for during the tick's events: sounds, a question, a page.
void apply(const openrac_mod_pages_host& host) {
    const mods::UiRequests r = mods::take_ui_requests();

    // Each sound a mod asked for plays.
    for (const int sound : r.sounds) {
        cue(host, sound);
    }

    // A question opens only on the page that asked, and only one at a time.
    if (r.confirm && r.confirm_page == shown_page() && !g_hosted.asking) {
        g_hosted.asking = true;
        g_hosted.tag = r.tag;
        g_hosted.question = r.question;
        cue(host, OPENRAC_UI_SOUND_OPEN);
    }

    // A page a mod opened replaces or goes back from the one shown.
    if (r.open) {
        open(host, r.page);
    }
}

// Once a tick: follows the host's item on the screen, runs its page's input and events, and opens
// the main-menu item's page a mod asks for.
void update(const openrac_mod_pages_host& host) {
    // A host without the call shows no item.
    const int item = host.shown != nullptr ? host.shown() : -1;

    // A new item on the screen closes the page shown and opens the item's own.
    if (item != g_hosted.item) {
        // Buttons held as the Specials list leaves stay from the game, as a page's do (change).
        if (g_hosted.choosing) {
            g_state.swallow = g_state.held;
        }

        change(-1);
        g_hosted.item = item;
        // No item has no page.
        g_hosted.first = item >= 0 ? item_page(item) : -1;
        g_hosted.second = -1;
        g_hosted.choosing = has_chooser(item);
        g_hosted.choice = 0;
        change(shown_page());
    }

    // A page on the screen has the pad, its events and the mods' asks.
    if (shown_page() >= 0) {
        mods::ui_set_shown(shown_page(), g_hosted.asking);
        mods::ui_set_main_menu(false);
        input(host);
        tell(OPENRAC_UI_FRAME);
        apply(host);
        mods::ui_set_shown(shown_page(), g_hosted.asking);
        return;
    }

    mods::ui_set_shown(-1, false);

    // The Specials list has the pad; no mod's page is shown, so what the mods ask is dropped.
    if (g_hosted.choosing) {
        mods::ui_set_main_menu(false);
        (void)mods::take_ui_requests();
        chooser_input(host);
        return;
    }

    const bool main_menu = host.main_menu != nullptr && host.main_menu() != 0;
    const mods::UiRequests r = mods::take_ui_requests();

    // On the main menu a mod may open its main-menu item's page, through the host.
    if (main_menu && r.open && host.open_main != nullptr) {
        // Looks for the item whose page the mod asked for.
        for (int i = 0; i < mods::ui_main_item_count(); ++i) {
            // Only the item that opens the asked page is opened.
            if (mods::ui_main_item(i)->page == r.page) {
                host.open_main(i);
                break;
            }
        }
    }

    mods::ui_set_main_menu(main_menu);
}

// Writes `utf8`, as the game shows it, into `out` of `size` bytes.
void put(char* out, std::size_t size, const std::string& utf8) {
    std::snprintf(out, size, "%s", game_line(utf8).c_str());
}

// Fills the host's row `row` from `item`: its label, a choice's value and its flags.
void put_row(openrac_mod_pages_row& row, const mods::UiItem& item) {
    put(row.label, sizeof row.label, item.label);

    // A choice with values shows the one chosen, clamped to the last.
    if (item.kind == OPENRAC_UI_CHOICE && !item.choices.empty()) {
        put(row.value,
            sizeof row.value,
            item.choices[std::min<std::size_t>(item.choice, item.choices.size() - 1)]);
        row.flags |= OPENRAC_MOD_PAGES_ROW_CHOICE;
    }

    // A line of text is drawn as text, not as an item.
    if (item.kind == OPENRAC_UI_TEXT) {
        row.flags |= OPENRAC_MOD_PAGES_ROW_TEXT;
    }

    // A disabled item is drawn dim.
    if ((item.flags & OPENRAC_UI_DISABLED) != 0) {
        row.flags |= OPENRAC_MOD_PAGES_ROW_DISABLED;
    }
}

// Puts the open question in `out` on one line, its newlines made spaces; nothing without one.
void put_question(openrac_mod_pages_view& out) {
    // Only an open question is shown.
    if (g_hosted.asking) {
        out.asking = 1;
        std::string text = options_menu::game_text(g_hosted.question);

        std::replace(text.begin(), text.end(), '\n', ' ');
        std::snprintf(out.question, sizeof out.question, "%s", text.c_str());
    }
}

// Fills `out` with the Specials list (its title, each item's label, the cursor); false when the
// list is not on the screen.
bool chooser_view(openrac_mod_pages_view& out) {
    // Only the list on the screen is shown.
    if (!g_hosted.choosing) {
        return false;
    }

    std::memset(&out, 0, sizeof out);
    put(out.title, sizeof out.title, kSpecialsList);
    out.rows = std::min<int>(mods::ui_specials_item_count(), OPENRAC_MOD_PAGES_ROWS);
    out.cursor = g_hosted.choice;

    // Each item is a row to choose, named by its label.
    for (int i = 0; i < out.rows; ++i) {
        put(out.row[i].label, sizeof out.row[i].label, mods::ui_specials_item(i)->label);
    }

    return true;
}

}  // namespace hosted

}  // namespace

// NOLINTBEGIN(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast): GREF and G, guest.h's C macros, cast through void*

// NOLINTNEXTLINE(readability-function-size): update holds rac1's addresses; that logic is P3-02's
void update(int loaded_overlay) {
    // A game whose host C draws the mods' pages (rac2): it says which is on the screen.
    if (const openrac_mod_pages_host* host = openrac_game_mod_pages; host != nullptr) {
        static_cast<void>(loaded_overlay);
        hosted::update(*host);
        return;
    }

    const openrac_front_end* fe = front_end();

    // Only the boot program's menus while the title stays (a game a mod's page started leaves it:
    // the movies and the load after it have the pad). The main menu has the port's Exit even with
    // no mod's item.
    // The title's exit word is 0 while the title stays; a game without the word never leaves.
    const int title_exit =
        fe != nullptr && fe->title_exit != 0 ? GREF(std::int16_t, fe->title_exit) : 0;

    // Off the title's menus the mods' main-menu pages close and the moved frames go back.
    if (fe == nullptr || !menus_up(loaded_overlay == OPENRAC_OVERLAY_EXE, title_exit)) {
        // A page shown when the menus went is told it left.
        if (fe != nullptr && g_state.shown >= 0) {
            change_page(*fe, -1);
        }

        // The frames and rows moved go back to the game, once anything was built.
        if (fe != nullptr && g_state.built) {
            unfit(*fe);
            unraise(*fe);
            unfollow();
        }

        g_state.game = -1;
        g_state.shown = -1;
        mods::ui_set_shown(-1, false);
        mods::ui_set_main_menu(false);
        mods::take_ui_requests();

        // In a level: the pause menu's pages of the mods' items.
        if (fe != nullptr && loaded_overlay != OPENRAC_OVERLAY_EXE && loaded_overlay >= 0) {
            pause::update(*fe);
        } else {
            pause::reset();
        }

        return;
    }

    pause::reset();

    build(*fe);
    patch_main(*fe);
    exit_menu::update_title(*fe);
    // A page is on the screen once its switch is over.
    const bool settled = GREF(std::int32_t, fe->page_menu + kState) != kSwitching;
    const int game = settled ? game_page_of(word(fe->page_menu + kCurrent)) : -1;

    // A new game page, or a new mod page on it, changes the page shown.
    if (game != g_state.game || mod_page_of(game) != g_state.shown) {
        change_page(*fe, game);
    }

    // The title's main menu itself on the screen: a mod may open its main-menu item's page.
    const bool main_menu = settled && word(fe->page_menu + kCurrent) == fe->main_page;

    // A mod's page on the screen has the pad, its events and the mods' asks.
    if (g_state.shown >= 0) {
        mods::ui_set_shown(g_state.shown, g_state.asking);
        mods::ui_set_main_menu(false);
        input(*fe);
        send(g_state.shown, OPENRAC_UI_FRAME);
        apply(*fe);
        mods::ui_set_shown(g_state.shown, g_state.asking);
    } else {
        mods::ui_set_shown(-1, false);
        const mods::UiRequests r = mods::take_ui_requests();

        // On the main menu a mod may open its main-menu item's page.
        if (main_menu && r.open) {
            open_main_item(*fe, r.page);
        }

        mods::ui_set_main_menu(main_menu);
    }

    // The page shown is put again each tick, so a mod's changes show at once.
    if (g_state.game >= 0 && g_state.shown >= 0) {
        show(g_state.game, g_state.shown);
    }

    // A switch's page, made ready before it shows.
    const int to = game_page_of(word(fe->page_menu + kNext));

    // A switch to a mod's page fills it first, so it never shows stale texts.
    if (to >= 0 && to != g_state.game && mod_page_of(to) >= 0) {
        show(to, mod_page_of(to));
    }

    fit_frames(*fe);
    // After all that may ask for a switch (the game's pages, the Exit question, the mods' pages).
    follow_switch(*fe);
    raise_rows(*fe);
}

// NOLINTEND(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast)

void filter_pad(std::uint16_t& buttons) {
    const auto down = static_cast<std::uint16_t>(~buttons);
    const auto pressed = static_cast<std::uint16_t>(down & g_state.previous);  // newly down

    g_state.previous = buttons;

    // A pause page of a mod's whose Triangle the port has (its own back, a question): kept from
    // the game, and after, until let go.
    if (pause::g_pause.takes_back) {
        pause::g_pause.taken |= static_cast<std::uint16_t>(pressed & kTriangle);
        pause::g_pause.swallow |= static_cast<std::uint16_t>(down & kTriangle);
    } else {
        // Triangle stays kept from the game until it is let go.
        pause::g_pause.swallow &= down;
    }

    buttons = static_cast<std::uint16_t>(buttons | pause::g_pause.swallow);

    // With no page of a mod shown (nor the Specials list), the pad is the game's, but for what was
    // held as one left (the game would take it for a press: Triangle on the main menu closes it).
    if (g_state.shown < 0 && !hosted::g_hosted.choosing) {
        g_state.swallow &= down;
        g_state.held = 0;
        buttons = static_cast<std::uint16_t>(buttons | g_state.swallow);
        return;
    }

    g_state.held = down;
    g_state.pressed |= pressed;
    // Active low: every button up, so the game sees none.
    buttons = 0xFFFF;
}

int pause_item_text(int index) {
    return pause::kItemText + index;
}

int pause_title_text() {
    return pause::kTitleText;
}

int pause_row_text() {
    return pause::kRowText;
}

std::uint32_t text(int id) {
    // The pause menu's pages' texts.
    if (pause::g_pause.texts != 0 && id >= pause::kItemText
        && id < pause::kItemText + pause::kAllTexts) {
        return pause::text_at(id);
    }

    // While a question is open the memory card prompt's text is the question.
    if (id == kPromptText && g_state.asking) {
        return g_state.question;
    }

    // Only the texts of the pages made are this module's; any other id is someone else's.
    if (!g_state.built || id < kTextFirst || id >= kTextFirst + kTexts) {
        return 0;
    }

    return text_at(id);
}

}  // namespace openrac::frontend::mod_ui

namespace mod_ui = openrac::frontend::mod_ui;
namespace mods = openrac::mods;

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): a frozen C symbol of the game's contract (openrac/game_host.h)
const openrac_mod_pages_host* openrac_game_mod_pages = nullptr;

int openrac_mod_pages_items(int pause) {
    // The Specials page has one row for all the mods' items.
    return pause == 3   ? std::min(mods::ui_specials_item_count(), 1)
           : pause != 0 ? mods::ui_pause_item_count()
                        : mods::ui_main_item_count();
}

int openrac_mod_pages_label(int pause, int index, char* out, int size) {
    // A missing or empty buffer has no room for a label.
    if (out == nullptr || size <= 0) {
        return 0;
    }

    out[0] = 0;
    std::string label;

    // Pause items and main-menu items are kept apart by the mods.
    if (pause != 0) {
        const bool specials = pause == 3 || pause == 4;

        const mods::UiPauseItem* p =
            specials ? mods::ui_specials_item(index) : mods::ui_pause_item(index);

        // An index past the pause items names none.
        if (p == nullptr) {
            return 0;
        }

        label = p->label;

        // 2 (4): its page's title, for a description longer than a short label.
        if (const mods::UiPage* page = mods::ui_page(p->page);
            (pause == 2 || pause == 4) && page != nullptr && !page->title.empty()) {
            label = page->title;
        }

        // Several Specials items share the row, which names their list instead.
        if (specials && mods::ui_specials_item_count() > 1) {
            label = mod_ui::hosted::kSpecialsList;
        }
    } else {
        const mods::UiMainItem* m = mods::ui_main_item(index);

        // An index past the main-menu items names none.
        if (m == nullptr) {
            return 0;
        }

        label = m->label;
    }

    mod_ui::hosted::put(out, static_cast<std::size_t>(size), label);

    return 1;
}

int openrac_mod_pages_after(int index) {
    const mods::UiMainItem* m = mods::ui_main_item(index);

    // An index past the items goes after Options, the game's row 2.
    if (m == nullptr) {
        return 2;
    }

    // The game's row the item goes after, by its name.
    for (int i = 0; i < mod_ui::kGameRows; ++i) {
        // Only the row whose name the item gives.
        if (m->after == mod_ui::kGameItems[static_cast<std::size_t>(i)]) {
            return i;
        }
    }

    // An item naming no game item goes after Options, row 2.
    return 2;
}

namespace {

// Puts `boxes`, one for each row of `shown` in the game's 512 x 448 picture, in its rows; null
// where the game places them itself.
void place(mods::menu_rows::Shown& shown, const openrac_menu_row_box* boxes) {
    // Rows without a known place say so by their flag.
    if (boxes == nullptr) {
        return;
    }

    // One box a row.
    for (mods::menu_rows::Row& row : shown.rows) {
        row.x = boxes->x;
        row.y = boxes->y;
        row.width = boxes->width;
        row.height = boxes->height;
        row.flags |= OPENRAC_MENU_ROW_PLACED;
        ++boxes;
    }
}

}  // namespace

int openrac_menu_rows_options(
    int first, int count, int total, int cursor, const openrac_menu_row_box* boxes
) {
    mods::menu_rows::Shown shown =
        openrac::frontend::options_menu::shown_rows(first, count, total, cursor);

    place(shown, boxes);

    return mods::menu_rows::publish(OPENRAC_MENU_PAGES, std::move(shown)) ? 1 : 0;
}

int openrac_menu_rows_mod_page(int first, int count, const openrac_menu_row_box* boxes) {
    using mod_ui::hosted::g_hosted;
    const mods::UiPage* page = mods::ui_page(mod_ui::hosted::shown_page());
    mods::UiPage chooser;

    // With no page on the screen, the Specials list or nothing.
    if (page == nullptr) {
        // A page still flying in has no rows yet.
        if (!g_hosted.choosing) {
            return mods::menu_rows::taken(OPENRAC_MENU_PAGES) ? 1 : 0;
        }

        chooser.title = mod_ui::hosted::kSpecialsList;
        chooser.cursor = g_hosted.choice;

        // Each of the mods' items is a row to choose.
        for (int i = 0; i < mods::ui_specials_item_count(); ++i) {
            mods::UiItem item;

            item.label = mods::ui_specials_item(i)->label;
            chooser.items.push_back(std::move(item));
        }

        page = &chooser;
    }

    mods::menu_rows::Shown shown =
        mod_ui::shown_rows(*page, first, count, g_hosted.asking ? &g_hosted.question : nullptr);

    place(shown, boxes);

    return mods::menu_rows::publish(OPENRAC_MENU_PAGES, std::move(shown)) ? 1 : 0;
}

int openrac_menu_rows_save_marks(const int* marks, int slots, const openrac_menu_row_box* boxes) {
    mods::menu_rows::Shown shown;

    // A row for each marked slot, in the slots' order.
    for (int slot = 0; slot < slots; ++slot) {
        // A save made without mods has no label.
        if (marks[slot] == 0) {
            continue;
        }

        mods::menu_rows::Row row;

        row.item = slot;
        row.label = "MODS";

        // The slot's own box, where the game knows it.
        if (boxes != nullptr) {
            row.x = boxes[slot].x;
            row.y = boxes[slot].y;
            row.width = boxes[slot].width;
            row.height = boxes[slot].height;
            row.flags = OPENRAC_MENU_ROW_PLACED;
        }

        shown.rows.push_back(std::move(row));
    }

    shown.total = static_cast<int>(shown.rows.size());

    return mods::menu_rows::publish(OPENRAC_MENU_SAVE_MARKS, std::move(shown)) ? 1 : 0;
}

int openrac_mod_pages_view_of(openrac_mod_pages_view* out) {
    using mod_ui::hosted::put;
    const mods::UiPage* p = mods::ui_page(mod_ui::hosted::shown_page());

    // Nothing to show without a buffer.
    if (out == nullptr) {
        return 0;
    }

    // With no page on the screen, the Specials list or nothing.
    if (p == nullptr) {
        return mod_ui::hosted::chooser_view(*out) ? 1 : 0;
    }

    std::memset(out, 0, sizeof *out);
    put(out->title, sizeof out->title, p->title);
    out->list = (p->flags & OPENRAC_UI_LIST) != 0 ? 1 : 0;
    const int rows = std::min<int>(static_cast<int>(p->items.size()), OPENRAC_MOD_PAGES_ROWS);

    out->rows = rows;
    out->cursor = p->cursor;

    // Each row the host has room for gets its label, its value and its flags.
    for (int i = 0; i < rows; ++i) {
        mod_ui::hosted::put_row(out->row[i], p->items[static_cast<std::size_t>(i)]);
    }

    const int footer = std::min<int>(static_cast<int>(p->footer.size()), OPENRAC_MOD_PAGES_FOOTER);

    out->footer_lines = footer;

    // Each footer line the host has room for.
    for (int i = 0; i < footer; ++i) {
        put(out->footer[i], sizeof out->footer[i], p->footer[static_cast<std::size_t>(i)]);
    }

    mod_ui::hosted::put_question(*out);

    return 1;
}
