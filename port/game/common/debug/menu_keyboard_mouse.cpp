// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The Controls tab's Keyboard and mouse panel: the built-in keyboard and mouse's settings and keys
// (game/common/keyboard_mouse), changed in the game. Each change is saved to the settings file and
// used from the next tick (mods::set_built_in_setting). A key is changed by pressing the new one.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <format>
#include <imgui.h>
#include <string>
#include <string_view>
#include <vector>

#include <SDL3/SDL.h>

#include "debug/menu_ui.h"
#include "debug/overlay.h"
#include "key_labels.h"
#include "mods.h"
#include "openrac/keys.h"

namespace openrac::frontend::debug_overlay {
namespace {

// The built-in keyboard and mouse's id among the mods' settings.
constexpr const char* kId = "keyboard-mouse";
// The section of the gyro's settings: a controller's, shown on the Gamepad sub tab (the launcher's
// page shows it on its Gyro tab, ModPage.svelte).
constexpr std::string_view kGyro = "Gyro";
// A key capture gives up after this long without a press, in seconds.
constexpr double kCaptureTimeout = 6.0;

// What the panel remembers between frames: the row open, the key capture, the line shown at the top,
// the reset asked and the value being typed.
struct Panel {
    std::string open;              // the row showing its own rows
    std::string capture;           // the keybind waiting for a press
    bool add = false;              // the press adds a bind, else it replaces them
    double since = 0.0;            // ImGui's time the capture began
    std::string message;           // the line shown at the top, empty for the usual one
    bool reset_asked = false;      // Reset to defaults pressed once
    double reset_since = 0.0;      // ImGui's time it was pressed
    std::string typing;            // the number whose value is being typed
    std::array<char, 16> typed{};  // what is typed so far
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the panel's free functions carry
// no state pointer; only the window thread touches it (11.4)

// The panel's state, touched only by the menu's drawing and its event handler.
Panel g_panel;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Returns `v` with at most two decimals and no trailing zeros or point: "0.5", "2".
std::string number(double v) {
    std::string t = std::format("{:.2f}", v);

    // Trailing zeros go; the point and the integer part's digits stop it.
    while (t.back() == '0') {
        t.pop_back();
    }

    // A whole number has no point.
    if (t.back() == '.') {
        t.pop_back();
    }

    return t;
}

// How far one step of a number moves it: the manifest's step (as the launcher's slider), else a
// hundredth of its range, rounded to 1, 2 or 5 times a power of ten.
double step_of(const mods::Setting& s) {
    // The manifest's step; an integer's is rounded and never under 1.
    if (s.step) {
        return s.type == mods::SettingType::Int ? std::max(1.0, std::round(*s.step)) : *s.step;
    }

    // A number with an open end counts as a range of 10; a step is never under a thousandth.
    const double range = s.max && s.min ? *s.max - *s.min : 10.0;
    double step = std::pow(10.0, std::floor(std::log10(std::max(range / 100.0, 1e-3))));

    // The smallest of 1, 2 and 5 times the power of ten that reaches a hundredth of the range.
    for (const double m : {1.0, 2.0, 5.0}) {
        // This multiple is big enough.
        if (step * m >= range / 100.0) {
            step *= m;
            break;
        }
    }

    // An integer moves by a whole step of at least 1.
    return s.type == mods::SettingType::Int ? std::max(1.0, std::round(step)) : step;
}

// Returns a number setting's value as a double, whether it is stored as an integer or a float.
double value_of(const mods::SettingValue& v) {
    // An integer is held in `i`, a float in `f`.
    return v.type == mods::SettingType::Int ? static_cast<double>(v.i) : v.f;
}

// Returns the value `v` of setting `s` as the row shows it.
std::string shown(const mods::Setting& s, const mods::SettingValue& v) {
    // Each type has its own text.
    switch (s.type) {
        case mods::SettingType::Bool:
            // A switch reads On or Off.
            return v.b ? "On" : "Off";
        // A number as number() writes it.
        case mods::SettingType::Int:
        case mods::SettingType::Float:
            return number(value_of(v));
        // A choice by its name, found by its value.
        case mods::SettingType::Choice:
            // The choice's name, when the manifest gives one for it.
            for (std::size_t i = 0; i < s.choices.size(); ++i) {
                // This choice is the value, and it has a name.
                if (s.choices[i] == v.s && i < s.choice_names.size()) {
                    return s.choice_names[i];
                }
            }

            return v.s;
        // Text and a keybind as they are stored.
        case mods::SettingType::String:
        case mods::SettingType::Keybind:
        default:
            return v.s;
    }
}

// The binds of a keybind's text, "KeyW,MouseLeft", as names.
std::vector<std::string> binds_of(const std::string& text) {
    std::vector<std::string> out;
    std::size_t from = 0;

    // One bind a comma; the loop ends past the text's end.
    while (from <= text.size()) {
        const std::size_t comma = std::min(text.find(',', from), text.size());

        // Two commas in a row, or one at an end, give no bind.
        if (comma > from) {
            out.push_back(text.substr(from, comma - from));
        }

        from = comma + 1;
    }

    return out;
}

// Returns the binds as a keybind's text, comma-separated: "KeyW,MouseLeft".
std::string joined(const std::vector<std::string>& binds) {
    std::string out;

    // A comma before every bind but the first.
    for (const std::string& b : binds) {
        out += (out.empty() ? "" : ",") + b;
    }

    return out;
}

// The binds as a player reads them: "Space / Left click".
std::string shown_binds(const std::vector<std::string>& binds) {
    std::string out;

    // A slash between the binds' labels.
    for (const std::string& b : binds) {
        out += (out.empty() ? "" : " / ") + keys::menu_label(b);
    }

    return out;
}

// Saves setting `key` as the manifest literal `literal`. False when it is refused, which the panel's
// top line then says.
bool set(const std::string& key, const std::string& literal) {
    // An out of range or ill-formed value is refused and the line says so.
    if (!mods::set_built_in_setting(kId, key, literal)) {
        g_panel.message = "That value is refused";
        return false;
    }

    g_panel.message.clear();

    return true;
}

// Saves number `v` as setting `s`, held within its ends and an integer rounded to the nearest.
void set_number(const mods::Setting& s, double v) {
    v = std::clamp(v, s.min.value_or(v), s.max.value_or(v));

    // An integer is written whole, a float with number()'s decimals.
    if (s.type == mods::SettingType::Int) {
        set(s.key, std::to_string(static_cast<long long>(std::llround(v))));
    } else {
        set(s.key, number(v));
    }
}

// Saves `binds` as keybind `key`, a quoted text literal.
void set_binds(const std::string& key, const std::vector<std::string>& binds) {
    set(key, "\"" + joined(binds) + "\"");
}

// Another key of the same group with one of these binds, as the launcher marks it: a play key and
// a menu key may share one (menu keys are only read in menus).
bool clashes(const mods::Setting& s, const std::vector<std::string>& binds) {
    // Each other keybind of the same group.
    for (const mods::Setting* other : mods::built_in_settings(kId)) {
        // The setting itself, a setting that is no key, and keys of other groups never clash.
        if (other->key == s.key || other->type != mods::SettingType::Keybind
            || other->group != s.group) {
            continue;
        }

        // One shared bind is a clash.
        for (const std::string& b : binds_of(mods::built_in_setting(kId, other->key).value.s)) {
            // This bind is one of `binds` too.
            if (std::find(binds.begin(), binds.end(), b) != binds.end()) {
                return true;
            }
        }
    }

    return false;
}

// Draws a row with `label` at the left and `value` at the right in `ink` (0: gold). True when pressed.
bool value_row(const std::string& label, const std::string& value, ImU32 ink = 0) {
    // An ink of 0 picks the usual gold.
    const ImU32 shown_ink = ink != 0 ? ink : ui().gold;

    // The value's text ends at the row's right, centred on its middle.
    return menu_row(label.c_str(), ui().text, [&](ImDrawList* list, ImVec2 right) {
        const ImVec2 size = ImGui::CalcTextSize(value.c_str());
        list->AddText(ImVec2(right.x - size.x, right.y - size.y * 0.5f), shown_ink, value.c_str());
    });
}

// Draws a dim row set in under the open setting (six spaces in). True when pressed.
bool sub(const std::string& label) {
    return menu_row(("      " + label).c_str(), ui().soft);
}

// The row just drawn is the setting's: its own help in the help pane.
void hover(const mods::Setting& s) {
    note_hover_row(static_cast<int>(menu::Id::KeyboardMouse), s.section, s.name, s.description);
}

// The decimals a number is shown with: its step's (0.01: two).
int decimals_of(double step) {
    int d = 0;

    // At most four decimals; one more each time the step is not yet whole at that scale (1e-6 allows
    // the float's error).
    while (d < 4
           && std::fabs(step * std::pow(10.0, d) - std::round(step * std::pow(10.0, d))) > 1e-6) {
        ++d;
    }

    return d;
}

// The row where the value of number setting `s` is typed, while it is typed, else the row that
// starts it. `low` is its low end, `step` its step, `now` its value and `places` its decimals.
void typed_value_rows(const mods::Setting& s, double low, double step, double now, int places) {
    // The typing row while this value is typed, else the row that starts it.
    if (g_panel.typing == s.key) {
        // The value typed: Enter keeps it (within the ends, on a step), Escape or leaving drops it.
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);

        // The field takes the keyboard when it appears, and back after the focus left everything.
        if (ImGui::IsWindowAppearing() || !ImGui::IsAnyItemActive()) {
            ImGui::SetKeyboardFocusHere();
        }

        const bool done = ImGui::InputText(
            "##typed",
            g_panel.typed.data(),
            g_panel.typed.size(),
            ImGuiInputTextFlags_CharsDecimal | ImGuiInputTextFlags_EnterReturnsTrue
        );

        // Enter was pressed.
        if (done) {
            // strtod, not from_chars: libc++ (Linux builds) has no floating-point from_chars.
            // NOLINTNEXTLINE(misc-const-correctness): strtod's end parameter is a char**
            char* end = nullptr;
            const double typed = std::strtod(g_panel.typed.data(), &end);

            // Only a whole, finite number is kept, moved onto the nearest step.
            if (end != g_panel.typed.data() && *end == '\0' && std::isfinite(typed)) {
                set_number(s, low + std::round((typed - low) / step) * step);
            }

            g_panel.typing.clear();
        } else if (ImGui::IsItemDeactivated() || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            // Leaving the field or Escape drops what was typed.
            g_panel.typing.clear();
        }
    } else if (sub("Type a value")) {
        // The field starts with the value shown, cut to fit with its closing zero.
        g_panel.typing = s.key;
        const std::string text = std::format("{:.{}f}", now, places);

        g_panel.typed.fill('\0');
        std::copy_n(
            text.begin(), std::min(text.size(), g_panel.typed.size() - 1), g_panel.typed.begin()
        );
    }
}

// A number with both ends: a slider on its steps (the arrows a step, Shift ten), its label opening
// a row to type the value exactly and one back to the default. setting_rows calls it only when
// both ends are set.
void number_rows(const mods::Setting& s, const mods::SettingValue& v, bool open) {
    const double step = step_of(s);
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access): setting_rows calls it with both ends set
    const double low = *s.min;
    const double now = value_of(v);
    // NOLINTNEXTLINE(bugprone-unchecked-optional-access): setting_rows calls it with both ends set
    const int count = static_cast<int>(std::lround((*s.max - low) / step));
    const int index = static_cast<int>(std::lround((now - low) / step));
    const int places = decimals_of(step);
    bool label = false;

    const int next = menu_number_slider(
        s.name.c_str(), index, count, std::format("{:.{}f}", now, places), &label
    );
    hover(s);

    // The slider moved: its index times the step from the low end is the value.
    if (next != index) {
        set_number(s, low + next * step);
    }

    // The label pressed opens the setting's rows, or shuts them when they are open.
    if (label) {
        // An open row shuts; another opens.
        g_panel.open = open ? "" : s.key;
        g_panel.typing.clear();
    }

    // A shut setting shows only its slider.
    if (!open) {
        return;
    }

    typed_value_rows(s, low, step, now, places);

    // A row back to the default, while the value is another.
    if (value_of(s.fallback) != now
        && sub("Default (" + std::format("{:.{}f}", value_of(s.fallback), places) + ")")) {
        set_number(s, value_of(s.fallback));
    }
}

// Returns the text of a keybind's row: the prompt while `waiting` for a press, else its `binds`.
std::string keybind_text(bool waiting, const std::vector<std::string>& binds) {
    // Waiting for a press, no bind, or the binds.
    if (waiting) {
        return "press a key, button or the wheel (Esc: cancel)";
    }

    // A key with no bind says so.
    if (binds.empty()) {
        return "nothing";
    }

    return shown_binds(binds);
}

// Draws keybind setting `s`, whose value is `v`: its row, and under it Replace, Add, Remove and
// Default while it is `open`.
void keybind_rows(const mods::Setting& s, const mods::SettingValue& v, bool open) {
    const std::vector<std::string> binds = binds_of(v.s);
    const bool waiting = g_panel.capture == s.key;

    const std::string text = keybind_text(waiting, binds);
    // Amber while waiting or when another key of the group has one of these binds.
    const ImU32 ink = waiting || clashes(s, binds) ? ui().amber : 0;

    // A press opens the key's rows, or shuts them when they are open.
    if (value_row(s.name, text, ink)) {
        g_panel.open = open ? "" : s.key;
    }

    hover(s);

    // The open key's own rows, hidden while it waits for a press.
    if (open && !waiting) {
        // The next press takes the binds' place.
        if (sub("Replace")) {
            g_panel.capture = s.key;
            g_panel.add = false;
            g_panel.since = ImGui::GetTime();
        }

        // A key may have as many binds as its manifest allows; the next press is one more.
        if (binds.size() < static_cast<std::size_t>(s.binds) && sub("Add a key")) {
            g_panel.capture = s.key;
            g_panel.add = true;
            g_panel.since = ImGui::GetTime();
        }

        // A row to remove each bind.
        for (const std::string& b : binds) {
            // Removing it saves the rest.
            if (sub("Remove " + keys::menu_label(b))) {
                std::vector<std::string> rest = binds;

                std::erase(rest, b);
                set_binds(s.key, rest);
            }
        }

        // A row back to the default binds, while they are others.
        if (v.s != s.fallback.s && sub("Default (" + shown_binds(binds_of(s.fallback.s)) + ")")) {
            set(s.key, "\"" + s.fallback.s + "\"");
        }
    }
}

// Draws the rows of open number setting `s` with an open end, whose value is `v`: a step down, a
// step up, and back to the default.
void step_rows(const mods::Setting& s, const mods::SettingValue& v) {
    const double now = value_of(v);
    const double step = step_of(s);

    // One step down.
    if (sub("Lower (-" + number(step) + ")")) {
        set_number(s, now - step);
    }

    // One step up.
    if (sub("Raise (+" + number(step) + ")")) {
        set_number(s, now + step);
    }

    // Back to the default, while the value is another.
    if (value_of(s.fallback) != now && sub("Default (" + number(value_of(s.fallback)) + ")")) {
        set_number(s, value_of(s.fallback));
    }
}

// Does what a press on the row of setting `s`, whose value is `v`, does: flips a switch, moves a
// choice on, or opens or shuts the rows of any other (`open` says whether they are open).
void press_setting(const mods::Setting& s, const mods::SettingValue& v, bool open) {
    // What a press does depends on the type.
    switch (s.type) {
        // A switch flips.
        case mods::SettingType::Bool:
            set(s.key, v.b ? "false" : "true");
            break;
        // A choice moves to the next, round to the first; an unknown value goes to the first.
        case mods::SettingType::Choice: {
            const auto it = std::find(s.choices.begin(), s.choices.end(), v.s);
            const std::size_t next =
                it == s.choices.end() ? 0 : (it - s.choices.begin() + 1) % s.choices.size();

            // A choice with no choices has nothing to move to.
            if (!s.choices.empty()) {
                set(s.key, "\"" + s.choices[next] + "\"");
            }

            break;
        }
        // A number with an open end, or text: its rows open or shut.
        case mods::SettingType::Int:
        case mods::SettingType::Float:
        case mods::SettingType::String:
        case mods::SettingType::Keybind:
        default:
            g_panel.open = open ? "" : s.key;
            break;
    }
}

// Draws setting `s`, whose value is `v`: its row, and the rows under it when it is open.
void setting_rows(const mods::Setting& s, const mods::SettingValue& v) {
    const bool open = g_panel.open == s.key;

    ImGui::PushID(s.key.c_str());

    // A key: its binds, and under it Replace, Add, Remove and Default.
    if (s.type == mods::SettingType::Keybind) {
        keybind_rows(s, v, open);
        ImGui::PopID();
        return;
    }

    // A number with both ends is a slider.
    if ((s.type == mods::SettingType::Int || s.type == mods::SettingType::Float) && s.min
        && s.max) {
        number_rows(s, v, open);
        ImGui::PopID();
        return;
    }

    // A press flips a switch, moves a choice on, and opens or shuts any other.
    if (value_row(s.name, shown(s, v))) {
        press_setting(s, v, open);
    }

    hover(s);

    // An open number with an open end moves a step at a time.
    if (open && (s.type == mods::SettingType::Int || s.type == mods::SettingType::Float)) {
        step_rows(s, v);
    }

    ImGui::PopID();
}

// Whether the settings are as a preset (null: the defaults) sets them.
bool is_preset(
    const std::vector<const mods::Setting*>& all,
    const std::vector<mods::Preset>& presets,
    const mods::Preset* preset
) {
    return std::all_of(all.begin(), all.end(), [&](const mods::Setting* s) {
        return !mods::preset_covers(*s, presets)
               || mods::same_value(
                   *s, mods::preset_value(*s, preset), mods::built_in_setting(kId, s->key).value
               );
    });
}

// Sets every setting `presets` cover to its value in `preset` (null: the defaults).
void apply_preset(
    const std::vector<const mods::Setting*>& all,
    const std::vector<mods::Preset>& presets,
    const mods::Preset* preset
) {
    // A setting no preset names keeps its value.
    for (const mods::Setting* s : all) {
        // This one is a preset's.
        if (mods::preset_covers(*s, presets)) {
            set(s->key, mods::setting_literal(*s, mods::preset_value(*s, preset)));
        }
    }
}

// The bind a turn of the wheel presses, up and down first; none for a turn of 0.
int wheel_bind(const SDL_MouseWheelEvent& wheel) {
    // Up and down come before right and left.
    if (wheel.y > 0.0f) {
        return OPENRAC_BIND_WHEEL_UP;
    }

    // Down.
    if (wheel.y < 0.0f) {
        return OPENRAC_BIND_WHEEL_DOWN;
    }

    // Right.
    if (wheel.x > 0.0f) {
        return OPENRAC_BIND_WHEEL_RIGHT;
    }

    // Left.
    if (wheel.x < 0.0f) {
        return OPENRAC_BIND_WHEEL_LEFT;
    }

    return OPENRAC_BIND_NONE;
}

// The bind an SDL event presses, or none.
int bind_of(const SDL_Event& e) {
    // Each kind of press by its own field.
    switch (e.type) {
        // A key held down repeats; only the first press counts.
        case SDL_EVENT_KEY_DOWN:
            return e.key.repeat ? OPENRAC_BIND_NONE : static_cast<int>(e.key.scancode);
        // The five mouse buttons the binds name.
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            // SDL's button number to the bind.
            switch (e.button.button) {
                case SDL_BUTTON_LEFT:
                    return OPENRAC_BIND_MOUSE_LEFT;
                case SDL_BUTTON_MIDDLE:
                    return OPENRAC_BIND_MOUSE_MIDDLE;
                case SDL_BUTTON_RIGHT:
                    return OPENRAC_BIND_MOUSE_RIGHT;
                case SDL_BUTTON_X1:  // the side button nearer the wrist
                    return OPENRAC_BIND_MOUSE_BACK;
                case SDL_BUTTON_X2:  // the side button further forward
                    return OPENRAC_BIND_MOUSE_FORWARD;
                // A button the binds do not name.
                default:
                    return OPENRAC_BIND_NONE;
            }

        // The wheel by the way it turned, up and down first.
        case SDL_EVENT_MOUSE_WHEEL:
            return wheel_bind(e.wheel);
        // Any other event presses nothing.
        default:
            return OPENRAC_BIND_NONE;
    }
}

// Returns the name the Presets row shows for choice `lit` of `choices`: Custom when it is past the
// end (none lit), Default for null, else the preset's name.
std::string preset_name(const std::vector<const mods::Preset*>& choices, std::size_t lit) {
    // None lit is Custom, null is Default, else the preset's name.
    if (lit == choices.size()) {
        return "Custom";
    }

    // Null is Default.
    if (choices[lit] == nullptr) {
        return "Default";
    }

    return choices[lit]->name;
}

// Draws the Presets row over settings `all`: the choice they match, and a press that sets the next.
void presets_row(
    const std::vector<const mods::Setting*>& all, const std::vector<mods::Preset>& presets
) {
    // The choices: Default (unless a preset is "default"), then the presets; null is Default.
    std::vector<const mods::Preset*> choices;

    // Default is first unless a preset has its id.
    if (std::none_of(presets.begin(), presets.end(), [](const mods::Preset& p) {
            return p.id == "default";
        })) {
        choices.push_back(nullptr);
    }

    // The presets after it, in the manifest's order.
    for (const mods::Preset& p : presets) {
        choices.push_back(&p);
    }

    std::size_t lit = choices.size();

    // The first choice the settings match is lit; none lit is Custom.
    for (std::size_t i = 0; i < choices.size() && lit == choices.size(); ++i) {
        // The settings are as this choice sets them.
        if (is_preset(all, presets, choices[i])) {
            lit = i;
        }
    }

    const std::string name = preset_name(choices, lit);

    // A press sets the next choice, from Custom the first.
    if (value_row("Presets", name)) {
        apply_preset(all, presets, choices[lit == choices.size() ? 0 : (lit + 1) % choices.size()]);
    }

    note_hover_row(
        static_cast<int>(menu::Id::KeyboardMouse),
        "",
        "Presets",
        "Sets the keys (and the settings a preset names) at once. Custom: your own."
    );
}

// Draws the Reset to defaults row over settings `all`: a first press asks, a second resets them.
void reset_row(const std::vector<const mods::Setting*>& all) {
    // Asked once, done on the second press (the launcher asks too).
    // The question lapses after the same time a capture does.
    if (g_panel.reset_asked && ImGui::GetTime() - g_panel.reset_since > kCaptureTimeout) {
        g_panel.reset_asked = false;
    }

    // A press asks, a second press resets.
    if (value_row(
            "Reset to defaults", g_panel.reset_asked ? "Press again to reset" : "", ui().amber
        )) {
        // The second press: every setting back to its default.
        if (g_panel.reset_asked) {
            // Each one saved as its default's literal.
            for (const mods::Setting* p : all) {
                set(p->key, mods::setting_literal(*p, p->fallback));
            }
        }

        g_panel.reset_asked = !g_panel.reset_asked;
        g_panel.reset_since = ImGui::GetTime();
    }

    note_hover_row(
        static_cast<int>(menu::Id::KeyboardMouse),
        "",
        "Reset to defaults",
        "Every keyboard and mouse setting back to its default. Press it twice."
    );
}

// Draws settings `all` under their sections, the gyro's left for keyboard_mouse_gyro.
void section_rows(const std::vector<const mods::Setting*>& all) {
    // The settings under their sections, the sections in the order each first appears (as the
    // launcher shows them, lib/plugins.ts settingGroups).
    std::vector<std::string> sections;

    // Each section once, where it first appears.
    for (const mods::Setting* p : all) {
        // A section not yet listed.
        if (std::find(sections.begin(), sections.end(), p->section) == sections.end()) {
            sections.push_back(p->section);
        }
    }

    // A heading and a card for each named section; the unnamed one stays in the card above.
    for (const std::string& section : sections) {
        // The gyro's section is drawn elsewhere.
        if (section == kGyro) {
            continue;  // on the Gamepad sub tab (keyboard_mouse_gyro)
        }

        // A named section closes the card before and opens its own.
        if (!section.empty()) {
            card_end();
            menu_heading(section.c_str());
            card_begin();
        }

        // The section's settings, in the manifest's order.
        for (const mods::Setting* p : all) {
            // This one is in the section.
            if (p->section == section) {
                setting_rows(*p, mods::built_in_setting(kId, p->key).value);
            }
        }
    }
}

}  // namespace

bool keyboard_mouse_shown() {
    return !mods::built_in_settings(kId).empty();
}

void keyboard_mouse_panel() {
    // A capture with no press for too long gives up and says so.
    if (!g_panel.capture.empty() && ImGui::GetTime() - g_panel.since > kCaptureTimeout) {
        g_panel.capture.clear();
        g_panel.message = "No press came: nothing was changed";
    }

    // A shut menu waits for no press.
    if (!s.menu_open) {
        g_panel.capture.clear();
    }

    // At the top, as the launcher's mod page: the line on saving, the presets and the reset.
    if (!g_panel.message.empty()) {
        menu_note(g_panel.message.c_str(), ui().err);
    } else {
        // No message: the usual line.
        menu_note("Changes save as you make them, and count at once.", ui().soft);
    }

    const std::vector<const mods::Setting*> all = mods::built_in_settings(kId);
    const std::vector<mods::Preset> presets = mods::built_in_presets(kId);

    // The Presets row only when the keyboard and mouse have presets.
    if (!presets.empty()) {
        presets_row(all, presets);
    }

    reset_row(all);
    section_rows(all);
}

void keyboard_mouse_gyro() {
    std::vector<const mods::Setting*> gyro;

    // The gyro's settings, in the manifest's order.
    for (const mods::Setting* p : mods::built_in_settings(kId)) {
        // This one is the gyro's.
        if (p->section == kGyro) {
            gyro.push_back(p);
        }
    }

    // No gyro settings: no heading either.
    if (gyro.empty()) {
        return;
    }

    menu_heading(std::string(kGyro).c_str());
    card_begin();

    // One row each, in one card.
    for (const mods::Setting* p : gyro) {
        setting_rows(*p, mods::built_in_setting(kId, p->key).value);
    }

    card_end();
}

bool keyboard_mouse_capture_event(const SDL_Event& e) {
    // No key waits for a press: the event goes on to the game.
    if (g_panel.capture.empty()) {
        return false;
    }

    // Escape cancels the capture and changes nothing.
    if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_ESCAPE) {
        g_panel.capture.clear();
        return true;
    }

    const int bind = bind_of(e);
    // A bind with no name cannot be saved.
    const char* name = bind != OPENRAC_BIND_NONE ? openrac_bind_to_name(bind) : nullptr;

    // Not a press that can be a bind.
    if (name == nullptr) {
        // Another event (the release of the press that started it, a motion): not the answer, and
        // a key with no name (a media key) is not one either.
        return e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN
               || e.type == SDL_EVENT_MOUSE_WHEEL;
    }

    const std::string key = g_panel.capture;

    // Adding keeps the key's binds; replacing starts from none.
    g_panel.capture.clear();
    std::vector<std::string> binds = g_panel.add
                                         ? binds_of(mods::built_in_setting(kId, key).value.s)
                                         : std::vector<std::string>{};

    // A bind already there is not added twice.
    if (std::find(binds.begin(), binds.end(), name) == binds.end()) {
        binds.emplace_back(name);
    }

    set_binds(key, binds);

    return true;
}

}  // namespace openrac::frontend::debug_overlay
