// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The online front end's controls. A screen is a function that runs every frame: it cuts the
// picture into areas and calls one method per control, which draws it and says at once whether the
// player chose it. The pad, the keyboard, the mouse and a finger all move one selection, so a
// player can change devices in the middle of a screen without losing their place.
//
// The selection belongs to a layer: the screen, or a popup over it. Only the top layer reads input,
// and a layer finds its selection where it left it. An arrow no control used moves to the nearest
// control that way.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "mpui/front/input.h"
#include "mpui/front/painter.h"
#include "mpui/front/theme.h"

namespace openrac::mpui::front {

// Names a control for as long as its screen shows it.
using Id = std::uint32_t;

// Returns the id of `name`, or of row or item `key` of it.
Id make_id(std::string_view name, std::uint64_t key = 0);

// The menu sounds a frame asks for, one bit each.
enum MenuSound : std::uint32_t {
    SOUND_MOVE = 1u << 0,
    SOUND_SELECT = 1u << 1,
    SOUND_BACK = 1u << 2,
    SOUND_DENIED = 1u << 3,
};

// What the player does with one control this frame.
struct Item {
    bool focused = false;  // The selection is on it.
    bool hovered = false;  // The pointer is over it.
    bool held = false;     // The pointer pressed it and is still down.
    bool chosen = false;   // Cross, Enter, a click or a tap.
    bool enabled = true;   // It can be chosen.
};

// A row of a list while it is drawn.
struct ListRow {
    int index = 0;
    Area area;
    Item item;
};

// What a list did this frame. An index is -1 for none.
struct ListResult {
    int cursor = -1;       // The row the selection was last on.
    int chosen = -1;       // The row chosen.
    bool focused = false;  // The selection is in the list.
};

// A list's shape.
struct ListSpec {
    std::string_view name;
    int count = 0;
    float pitch = theme::kRow;
    bool lines = true;  // The line under every row; off where the rows draw it.
    // Returns the stable key of a row, so the selection stays on it when rows come and go. Unset:
    // the row's index.
    std::function<std::uint64_t(int)> key;
    // Returns whether a row is a heading, which the selection steps over. Unset: none is.
    std::function<bool(int)> heading;
    std::string_view empty;  // Shown in the middle of a list with no rows.
    // Keeps the scroll bar's place free without one, so the rows' right side never moves.
    bool steady = false;
};

// One command of the bar at the bottom of a screen.
struct Hint {
    std::uint32_t press = 0;  // The Press it stands for; a click on it sends the same press.
    std::string label;
    bool enabled = true;
};

// The controls' state from frame to frame, and the frame being made.
class Ui {
public:
    // Starts a frame on `canvas` with `input`.
    void begin(Canvas& canvas, const Input& input);
    // Ends it: moves the selection and forgets controls that are gone.
    void end();

    Painter& paint() { return *m_painter; }

    const Input& input() const { return m_input; }

    double time() const { return m_time; }

    // Starts the layer `name`, over what was drawn before it. A popup dims it. The layer under the
    // top one draws but reads no input.
    void begin_layer(std::string_view name, bool popup);
    void end_layer();

    // Whether the layer being drawn is the one the player is on.
    bool active() const { return m_reading; }

    // Returns whether `press` came this frame for this layer, and takes it, so that nothing else
    // answers it.
    bool take(std::uint32_t press);

    // Registers a control over `area` and draws the bar behind it when the selection is there.
    Item item(Id id, const Area& area, bool enabled = true, bool bar = true);

    // Puts the selection on `id`, when it is registered this frame or the next.
    void focus(Id id);
    // Puts the selection on `id` only when this layer has none yet.
    void focus_first(Id id);
    bool focused(Id id) const;

    // Returns a value that follows `target`, most of the way in `seconds`; the first call starts
    // at `target`, or at `from`.
    float glide(Id id, float target, float seconds);
    float glide_from(Id id, float from, float target, float seconds);

    // Asks for a menu sound.
    void sound(std::uint32_t sounds) { m_sounds |= sounds; }

    std::uint32_t take_sounds();

    // ---- Controls ----

    // A menu's command: wide capitals in the middle of the row, a line under it.
    bool command(
        const Area& area, std::string_view label, bool enabled = true, Colour colour = theme::kGold
    );

    // An action of a player's card or another short list: the same capitals, from the left.
    bool action(
        const Area& area, std::string_view label, bool enabled = true, Colour colour = theme::kGold
    );

    // An answer of a message box, as the game draws its OK: the label alone, the bar behind the
    // selected one.
    bool button(const Area& area, std::string_view label, bool enabled = true);

    // The frame of an option row: label left, line under. Returns what is left for the value, which
    // wants `value` units.
    Area option_row(const Area& area, std::string_view label, const Item& item, float value);

    // "NAME:            < value >". Returns -1 or 1 for a step, 2 for a choice by Cross or a
    // click on the value itself, 0 for nothing.
    int option(
        const Area& area, std::string_view label, std::string_view value, bool enabled = true
    );
    // The same on a control already registered, a list's row.
    int option(const Item& item, const Area& area, std::string_view label, std::string_view value);

    // The same row with a switch. Returns true when it was changed.
    bool toggle(const Area& area, std::string_view label, bool& on, bool enabled = true);
    bool toggle(const Item& item, const Area& area, std::string_view label, bool& on);

    // The same row with a track from 0 to 1, stepped by `step`. Returns true when it was changed.
    bool slider(
        const Area& area,
        std::string_view label,
        float& share,
        float step,
        std::string_view value,
        bool enabled = true
    );
    bool slider(
        const Item& item,
        const Area& area,
        std::string_view label,
        float& share,
        float step,
        std::string_view value
    );

    // A row of tabs, changed by L1 and R1 or a click. Returns the tab shown.
    int tabs(const Area& area, std::span<const std::string_view> labels, int current);

    // A list that scrolls. `row` draws one row; the list draws the bar and the scroll bar.
    ListResult list(
        const Area& area, const ListSpec& spec, const std::function<void(const ListRow&)>& row
    );
    // Returns the width the scroll bar of a list of `count` rows takes in `area`, 0 when all of them
    // fit, so that headings can stand over their columns.
    static float bar_width(const Area& area, int count, float pitch = theme::kRow);
    // Puts the list's selection on row `index` at its next frame.
    void list_select(std::string_view name, int index);

    // A text to read, `count` lines `pitch` high: the arrows, L1 and R1, the wheel and a finger
    // scroll it, and no line is selected. `row` draws a line. Returns whether it is longer than
    // `area`.
    bool reading(
        const Area& area,
        std::string_view name,
        int count,
        float pitch,
        const std::function<void(int, const Area&)>& row
    );
    // Returns how wide its lines are in an area `width` wide.
    static float reading_width(float width);

    // A line of text to type in, at most `most` characters. Returns true when the player finished
    // it with Enter, Send or Done. `secret` prints dots.
    bool text_field(
        const Area& area,
        std::string_view name,
        std::string& text,
        std::string_view placeholder,
        int most,
        bool secret = false
    );
    // Starts typing in the field `name`, as if the player had chosen it.
    void edit(std::string_view name);

    // Whether the player is typing.
    bool editing() const { return m_edit.id != 0; }

    void stop_editing();
    // Draws the on-screen keys over every other layer while the pad types. Called last.
    void draw_keys();

    // Names the commands of the bar at the bottom of the picture. The top layer's stand: a popup's
    // replace its screen's.
    void hints(std::vector<Hint> hints);

    // Adds one to them.
    void add_hint(Hint hint) { m_hints.push_back(std::move(hint)); }

    // Draws them in the frame's three plates, the choice at the left, the way back at the right and
    // the others between. A click on one arrives as its press in the next frame.
    bool draw_hints(const Area& left, const Area& middle, const Area& right);

    // Draws the button for `press` as the device in use names it. Returns its width.
    float prompt(Point at, float height, std::uint32_t press, float alpha = 1.0f);
    float prompt_width(float height, std::uint32_t press) const;

    // ---- Small drawings ----

    // The bars and the number of a round trip in milliseconds (-1: unknown), right-aligned.
    void ping(const Area& area, int ms);
    // A label in a small filled plate; returns its width.
    float chip(Point at, std::string_view label, Colour colour, Icon icon = Icon::NONE);

private:
    // A control registered this frame.
    struct Entry {
        Id id = 0;
        Area area;
        bool enabled = true;
        Id list = 0;  // The list it is a row of.
    };

    // A layer's selection, kept while the layer is away.
    struct LayerState {
        Id focus = 0;
        Id wanted = 0;               // focus()'s request, kept until the control appears.
        Area focus_area;             // Where the selection was drawn last.
        std::vector<Entry> entries;  // Last frame's controls.
        std::uint64_t seen = 0;      // The frame it was last drawn in.
    };

    // The scroll and the selection of a list, or the scroll of a text to read.
    struct ListState {
        int cursor = 0;
        std::uint64_t key = 0;
        bool has_key = false;
        int count = 0;
        float scroll = 0.0f;  // Units above the first row shown, as drawn.
        float target = 0.0f;  // Where the scroll is going.
        float grab = -1.0f;   // The pointer's place on the scroll bar's thumb while it is dragged.
        float pan = 0.0f;     // A finger's last height while it drags the rows.
        bool panning = false;
        std::uint64_t seen = 0;
    };

    // A value that glides.
    struct Motion {
        float value = 0.0f;
        std::uint64_t seen = 0;
    };

    // The text being typed.
    struct Edit {
        Id id = 0;
        std::size_t caret = 0;
        std::size_t anchor = 0;
        bool keys = false;  // The on-screen keys are up.
        bool capitals = false;
        int page = 0;
        std::string shown;    // The field's text as it prints.
        std::string pending;  // What the on-screen keys typed.
        std::uint32_t pending_edits = 0;
        std::uint64_t seen = 0;
    };

    // Moves the selection of the layer in force the way of `press`.
    void navigate(LayerState& layer, std::uint32_t press);
    // Returns the entry nearest `from` the way of `press`, or null.
    const Entry* nearest(const LayerState& layer, const Area& from, std::uint32_t press) const;
    // Draws the bar behind the selected control.
    void draw_bar(const Area& area, bool enabled);
    // Types this frame's input into `text`. Returns true when the player finished.
    bool type(std::string& text, int most);
    // Returns the control under the pointer among the top layer's of the last frame, or 0.
    Id find_hovered();
    // Scrolls rows `pitch` high by the wheel, a finger and their scroll bar, at most `most` units.
    void scroll(ListState& state, const Area& area, float pitch, float most);
    // Returns the scroll of the control `id` on its way to where it is going.
    float settle_scroll(const ListState& state, Id id);
    // Draws the bar at the right of `area`.
    void draw_scroll_bar(const ListState& state, const Area& area, float most);
    // Moves a list's selection by the pad and the keyboard.
    void move_list(ListState& state, const ListSpec& spec, int page);

    Painter* m_painter = nullptr;
    std::vector<Painter> m_painters;  // One, made each frame.
    Input m_input;
    double m_time = 0.0;
    std::uint64_t m_frame = 0;
    std::uint32_t m_sounds = 0;
    std::uint32_t m_presses = 0;   // What is left of the frame's presses.
    std::uint32_t m_injected = 0;  // Presses a click on a hint asks for, for the next frame.

    std::unordered_map<Id, LayerState> m_layers;
    std::vector<Id> m_stack;  // The layers being drawn.
    std::vector<Id> m_order;  // The layers drawn this frame, bottom first.
    Id m_top = 0;             // The top layer of the last frame.
    bool m_reading = false;   // The layer being drawn is the top one.

    Id m_hovered = 0;  // From the last frame's controls.
    Id m_pressed = 0;  // The control the pointer went down on.
    Point m_pressed_at;
    bool m_dragged = false;  // The pointer has left the place it went down at.

    std::vector<Hint> m_hints;
    std::unordered_map<Id, ListState> m_lists;
    std::unordered_map<Id, Motion> m_motions;
    Edit m_edit;
};

}  // namespace openrac::mpui::front
