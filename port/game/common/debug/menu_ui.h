// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The in-game menu's pieces, in the launcher's look (ui_colors.h, launcher/docs/STYLE.md): the rows
// of options on cards, their switches and arrows, the headings, buttons and notes, and the menu's
// entries (menu_catalog.h) drawn with them. The desktop's menu (debug/menu_window.cpp) and the touch
// screen's drawer (debug/drawer.cpp) are two frames around the same rows. Only the overlay's files
// include it.

#pragma once

#include <cstdint>
#include <functional>
#include <imgui.h>
#include <string>
#include <string_view>
#include <vector>

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_gamepad.h>

#include "audio/ui_sounds.h"
#include "debug/overlay.h"
#include "menu_catalog.h"
#include "ui_colors.h"

namespace openrac::frontend::debug_overlay {

// ---- The look ----

// The launcher's colours, as the launcher started the game with them.
const ui_colors::Colors& ui();

// A row or button held down or under the pointer: the launcher's --control-card-hi, a neutral lift.
ImU32 pressed_fill();
// A plain button's fill in place of a border: the launcher's --control-card, as the menu's
// controls sit on a panel.
ImU32 control_fill();
// The launcher's transitions: what changes eases to its new state over `seconds`; `id` is ImGui's.
float tween(ImGuiID id, float target, float seconds);

// One of the last item's parts that eases on its own (its press, its focus, a switch's knob).
ImGuiID item_part(const char* part);

constexpr float kFast = 0.15f;    // the launcher's --fast
constexpr float kMedium = 0.28f;  // --medium

// The tab a press of LB or RB (Page Up or Page Down on a keyboard) steps to: -1 back, 1 on, 0 none.
// Held, it steps again after a short wait and then at a steady pace, so a far tab is one hold away.
int tab_step();

// The launcher's --ease, near enough: fast at first, then settling. `t` from 0 to 1.
float ease_out(float t);

// Moves `at` (0 shut, 1 open) one frame towards open over kMedium, or towards shut over 0.2 s.
float slide(float at, bool open);

// The menu's typefaces (the launcher's and openrac.dev's Inter), added to ImGui's
// atlas beside the overlay's own font; each is ImGui's default font when its file could not be
// read. Set by add_menu_fonts.
struct MenuFonts {
    ImFont* body = nullptr;    // Inter, the rows
    ImFont* strong = nullptr;  // Inter SemiBold, the buttons
    ImFont* bar = nullptr;     // Inter Medium, the bar's tabs and chips (as thin as the logo)
    ImFont* head = nullptr;    // Inter SemiBold, the headings
    ImFont* title = nullptr;   // Inter SemiBold, larger: the open tab's name over its rows
    ImFont* small = nullptr;   // Inter SemiBold, smaller: a section's kicker, the version
    ImFont* panel = nullptr;   // Inter, the debug panel's and the other overlay windows' text
};

// The menu's typefaces, set once by add_menu_fonts; only the overlay's thread reads them.
// Kept as it is for main.cpp and debug_overlay.cpp, outside this pass; renamed when the overlay's
// state becomes an object (11.4).
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables,readability-identifier-naming)
extern MenuFonts menu_fonts;

// Adds the menu's typefaces to the atlas at s.ui_scale (debug_overlay.cpp's style_and_font).
void add_menu_fonts(bool touch);

// Reserve and then fill the multiplayer marks alongside the logo on every font rebuild.
int reserve_badges();
void fill_badges(int rect, unsigned char* pixels, int width);

// Publish the current menu marks once the game window is ready.
void load_match_badges();
// A tinted mark at the given point in the current menu.
void menu_badge(int icon, ImU32 colour, ImVec2 a, float side);

// The logo from the font atlas (debug_overlay.cpp, add_logo): its mark in `mark`, its name in
// `name`. `left_middle` is its left edge at the height of its letters.
void draw_logo(ImDrawList* list, ImVec2 left_middle, ImU32 mark, ImU32 name);

// The focus ring a gamepad or the keyboard moves, around the item drawn last.
void focus_ring(ImDrawList* list, ImVec2 a, ImVec2 b, float round);

// The main button's fill: the accent, flat; darker as `held`.
void primary_fill(ImDrawList* list, ImVec2 a, ImVec2 b, float round, float held);
// A panel's ground: a rounded rectangle from `top` at its top to `bottom` at its foot, with a glow
// of `glow` along its top `glow_depth` pixels, rounded at `corners`.
void panel_fill(
    ImDrawList* list,
    ImVec2 a,
    ImVec2 b,
    ImU32 top,
    ImU32 bottom,
    ImU32 glow,
    float glow_depth,
    float round,
    ImDrawFlags corners = ImDrawFlags_None
);
// Bands of `ink` at 35 degrees over [a, b], `strength` at its top left, fading out down and right.
void faint_stripes(ImDrawList* list, ImVec2 a, ImVec2 b, ImU32 ink, float strength);
// The light along a panel's top: its card coal with 8 % of the game's colour (--glow), as the
// launcher's page under its bar; more looks odd on the coal.
ImU32 panel_glow();

// An arrow as the launcher draws one, pointing `dx` (-1, 1) or, with `dx` 0, `dy` (1 down, -1 up).
void arrow(ImDrawList* list, ImVec2 tip, float dx, float dy, ImU32 ink);

// A soft shadow under the box [a, b]: `layers` faint copies, each a little larger, reaching
// `spread` out and moved `drop` down; `alpha` is one layer's opacity (0 to 1).
void soft_shadow(
    ImDrawList* list,
    ImVec2 a,
    ImVec2 b,
    float round,
    float spread,
    float drop,
    int layers,
    float alpha
);

// Draws a key or pad button as a rounded cap (menu footer, notifications), left edge at `x`,
// vertical centre at `middle`. Returns its width.
float key_cap(ImDrawList* list, float x, float middle, const std::string& key, float alpha);
// The width key_cap gives `key`: its text with 7 dp each side, at least as wide as it is high.
float key_cap_width(const std::string& key);
// A cap's height, 22 dp.
float key_cap_height();

// Keys pressed together as caps with a "+" between them ("Ctrl+F3"). Returns their width;
// draws them only when `list` is set.
float key_caps(ImDrawList* list, float x, float middle, std::string_view keys, float alpha);

// The game under the menu blurred and dimmed (menu_window.cpp): the desktop window's and the
// Android drawer's ground.
void game_backdrop(const ImGuiViewport* viewport, const Shown& shown, float ease);

// The make of the first controller connected, and a button's name as that make prints it
// (A, Cross, LB, R1 ...).
SDL_GamepadType pad_type();
std::string pad_name(SDL_GamepadType type, SDL_GamepadButton button);

// A pad's make, as it names the buttons SDL gives no label: Sony's, Nintendo's, or Xbox's names
// for any other pad.
enum class PadMake : std::uint8_t {
    Sony,
    Nintendo,
    Xbox,
};

// Returns the make of a pad of `type`.
PadMake pad_make(SDL_GamepadType type);

// Returns the name a pad of `make` gives a button: `sony`, `nintendo` or `xbox`.
const char* make_name(PadMake make, const char* sony, const char* nintendo, const char* xbox);

// Where to draw `text` so its letters (not its line box) are centred on `centre`: across by the
// ink, from the first letter's left edge to the last's right; down by a capital's height.
ImVec2 centred_text(ImFont* font, float size, std::string_view text, ImVec2 centre);

// The y to draw `font` text at so it lines up with caps centred at `middle`.
float beside_caps(const ImFont* font, float middle);

// ---- Rows on cards ----

// A section's rows on one card: begun before its first row, ended after its last.
void card_begin();
void card_end();

// A section's heading above its card, in the accent's gold.
void menu_heading(const char* title);

// A row of the card open now: its label at the left, `right` drawing what it shows at its right
// (from its right edge, inset, at its middle). True when it was pressed (a finger that dragged the
// rows along presses none). As high as a thumb on a touch screen, a little lower on a desktop.
// `right_width` > 0: what `right` draws takes that much, and a longer label ends in "...".
using RowRight = std::function<void(ImDrawList* list, ImVec2 right)>;

// What a row may show besides its label (a mod's tab, developer_menu_look): an icon before it,
// drawn by `icon` into the square from `a`, `size` wide; a bar under it filled `progress` of the way
// (0 to 1; negative: none), in the accent, or grey when `dim`.
struct RowExtra {
    // Draws the icon into its square; empty for a row with none.
    std::function<void(ImDrawList* list, ImVec2 a, float size)> icon;

    float progress = -1.0f;  // the bar's fill, 0 to 1; negative: no bar
    bool dim = false;        // the bar's fill in grey, not the accent
    bool quiet = false;      // a press plays no sound (a row to read, a locked one: the caller's)
};

// Draws a row as RowRight's comment says; `stable_id` keeps its id when its label changes.
bool menu_row(
    const char* label,
    ImU32 ink,
    const RowRight& right,
    float right_width = 0.0f,
    const char* stable_id = nullptr,
    const RowExtra* extra = nullptr
);
// A row with nothing on its right.
bool menu_row(const char* label, ImU32 ink = ui().text);

// A row that turns something on and off: true when pressed.
bool menu_switch(const char* label, bool on, bool enabled = true, const RowExtra* extra = nullptr);

// A row with its value between two arrows: -1 or 1 when it was moved back or on (a press on the
// value's left part moves it back, anywhere else on; left and right while it has the focus).
int menu_choice(
    const char* label,
    const std::string& value,
    bool can_lower = true,
    bool can_raise = true,
    bool enabled = true,
    const char* stable_id = nullptr,
    const RowExtra* extra = nullptr
);

// A slider's value, and the range and step it moves over.
struct SliderValue {
    int value = 0;    // The value now.
    int minimum = 0;  // The lowest value.
    int maximum = 0;  // The highest value.
    int step = 1;     // One step of an arrow, a key or the track.
};

// A percentage slider in a menu row, between two arrows: the new value after a drag, a tap on the
// track or an arrow, or left and right while it has the focus (the d-pad). Not `enabled`: greyed
// out, and the value stays.
int menu_percent_slider(const char* label, const SliderValue& slider, bool enabled = true);

// The same slider over `count` steps (0..count), its value shown as `text`: the new step after a
// drag, a tap or an arrow (Shift with an arrow moves ten). `label_pressed`, when given, is set when
// the row's label was pressed.
int menu_number_slider(
    const char* label, int index, int count, const std::string& text, bool* label_pressed = nullptr
);

// The launcher's primary button, across the space left.
bool menu_button(const char* label);

// Sub tabs over a tab's rows (Controls: Gamepad, Keyboard and mouse), as the launcher's page tabs:
// each a button of its own, the picked one (`current`) tinted in the accent, `helps[i]` the help
// pane's words for one under the pointer or the focus (as a row of entry `entry`). Returns the one
// picked now, `current` when none was pressed.
int menu_sub_tabs(
    const char* const* names, const char* const* helps, int count, int current, int entry
);

// A line of the card, in `ink` (the launcher's soft text by default): what is not pressed.
void menu_note(const char* line, ImU32 ink = ui().soft);

// A list of keys or buttons and what each does, one per line in a card, the caps on the left
// and the words lined up after them.
struct KeyRow {
    std::vector<std::string> keys;  // the caps, pressed together
    std::string does;               // what they do, after the caps
};

// Draws `rows` in the card open now, in two columns when they fit side by side.
void menu_key_rows(const std::vector<KeyRow>& rows);

// ---- The menu's entries ----

// Draws the entries of `tab` offered on `where` (menu::Where), a heading and a card for each
// section with anything to show. The entry under the pointer or the focus is kept in s.menu_hover
// (for the desktop's help). False when nothing of the tab is shown.
// With `only`, draws only the sections (by heading) it returns true for.
using SectionFilter = std::function<bool(std::string_view section)>;
bool draw_tab(menu::Tab tab, std::uint8_t where, const SectionFilter& only = {});

// The headings of `tab`'s sections with anything shown on `where`, in the menu's order.
std::vector<std::string_view> shown_sections(menu::Tab tab, std::uint8_t where);

// True for the Controls tab's controller sections (bindings, sticks, players); a touch screen
// shows them in their own panel next to the drawer.
bool controller_section(std::string_view section);

// The Controls tab: on a desktop with the built-in keyboard and mouse, as two sub tabs, Gamepad
// (the controller's sections and the gyro) and Keyboard and mouse, opening on the device in use;
// else draw_tab's one page. False when nothing of it is shown.
bool draw_controls_tab(std::uint8_t where);

// The multiplayer panel is shared by the desktop menu and mobile drawer.
void chat_panel(bool controls);
void open_chat_controls();
void drawer_chat_controls();
// Moves the drawer to the Multiplayer section, once it has laid it out.
void drawer_multiplayer();

// Says whether `tab` has anything to show on `where` now.
bool tab_shown(menu::Tab tab, std::uint8_t where);

// Draws entry `id` alone (its row, or nothing while it is hidden).
void draw_entry(menu::Id id, std::uint8_t where);

// Ends the game as the window's close button does (Quit, once confirmed).
void quit_game();

// Quit's confirmation as rows of the card open now: "Back to the game" first, so a press of A
// that came too soon does not quit, then "Quit game". Over them, unless `note` is false (the
// window's Quit page says it on the right), that the progress since the last save is lost.
void quit_confirm_rows(bool note = true);

// What the picture is drawn with ("Vulkan · Adreno ..."), for the menus' foot.
const std::string& menu_graphics_line();

// The key that opens and closes the menu, as the player reads it (menu_bar_key_label).
std::string menu_key_label();

// An entry's label now, and its help: what the catalog says, or what it says of itself now.
std::string entry_label(menu::Id id, std::uint8_t where);

// Remembers `entry` (a menu::Id) as the one under the pointer or the focus when the item drawn last
// is, for the desktop's help: a focus moved by a controller or keys wins over the pointer.
void note_hover(int entry);
// The same for a row of the entry's panel with help of its own: its heading (in place of the
// entry's), name and line take the help's place.
void note_hover_row(int entry, std::string section, std::string title, std::string help);

// ---- The Controls tab (debug/menu_controls.cpp) ----

// What one of the Controls tab's plain entries shows now (its file, its player, a setting).
struct ControlsRow {
    bool shown = true;      // false: the entry is left out
    bool enabled = true;    // false: drawn greyed out, takes no press
    std::string label;      // empty: the catalog's
    bool on = false;        // a switch's state
    std::string value;      // a choice's value, between its arrows
    bool can_lower = true;  // false: the back arrow is dim and a move back is denied
    bool can_raise = true;  // the same for the arrow on
};

// Returns what Controls entry `id` shows now.
ControlsRow controls_row(menu::Id id);

// Does what a plain Controls entry does: `by` -1 or 1 for a choice moved, 1 for a press.
void controls_act(menu::Id id, int by);

// Draws a Controls panel (menu::Kind::Panel): its rows on the card open now.
void draw_controls_panel(menu::Id id);

// The Keyboard and mouse panel (debug/menu_keyboard_mouse.cpp): whether there is one (the built-in
// keyboard and mouse is loaded), its rows, and its key capture: an SDL event taken as the new key
// (true: the event is used up).
bool keyboard_mouse_shown();
void keyboard_mouse_panel();

// The Storage tab's rows (debug/menu_files.cpp): each folder OpenRAC writes to, opened when pressed.
void file_places_panel();
// The built-in's gyro settings, a heading and a card of their own (the Gamepad sub tab).
void keyboard_mouse_gyro();
// The Keyboard and mouse panel's key capture: `e` taken as the new key; true when it is used up.
bool keyboard_mouse_capture_event(const SDL_Event& e);

// Each frame: a press awaited for a binding arrives, gives up after a while, or ends with the
// menu.
void controls_frame();

// Whether a press is awaited for a binding: the controllers' presses are not the menu's meanwhile.
bool controls_capturing();
void controls_cancel_capture();

// The mods' developer menus (mods::developer_menus): how many, a menu's title, and its items as
// rows, a heading for each group.
int mod_menu_count();
std::string mod_menu_title(int index);
void draw_mod_menu(int index);

// The menu's state as both frames share it: opening pauses the game (as an emulator's menu does)
// and closing leaves it as Keep paused says; a screenshot asked for is taken once it is gone.
void set_menu(bool open);
void menu_closed();

// The menu's own soft tones (audio/ui_sounds.h).
using MenuSound = audio::ui_sounds::Sound;
// Plays one now, unless one already played this frame (debug/menu_sound.cpp).
void menu_sound(MenuSound sound);
// Once a frame, after the menu is built: the menu opened or shut, its tab or page changed, the
// focus moved to another row.
void menu_sounds_frame();

}  // namespace openrac::frontend::debug_overlay
