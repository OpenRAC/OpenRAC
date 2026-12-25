// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The menu's Controls tab (menu_catalog.h's Controls entries): what each of the pad's controls is
// pressed from on a controller, changed by pressing the new button, and the sticks', the
// triggers' and the players' settings, as rows a controller, the keyboard or a pointer moves
// through. It edits the running game's controls file or the global one (controls_store.h); each
// change is written and applied at once, and a press held as it is bound waits for its release
// before it presses (platform/bindings.h's Latch).

#include <algorithm>
#include <cctype>
#include <format>
#include <imgui.h>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <SDL3/SDL.h>

#include "controls_store.h"
#include "debug/menu_ui.h"
#include "frontend.h"
#include "frontend/shortcuts.h"
#include "game/common/profile.h"
#include "mods.h"
#include "openrac/game_host.h"
#include "platform/bindings.h"
#include "platform/input.h"
#include "platform/players.h"
#include "platform/shortcut_keys.h"
#include "settings.h"

namespace openrac::frontend::debug_overlay {
namespace {

using controls::Scope;
using menu::Id;
using platform::Binding;
using platform::PadChord;

// A capture gives up after this long without a press, in seconds: a controller alone can always
// get out of it.
constexpr double kCaptureTimeout = 6.0;

// A controller's light while a button is pressed on it: the launcher's --ok.
constexpr ImU32 kLit = ui_colors::rgba(0x8f, 0xd6, 0x94);

// The controls' names as the rows show them, by settings key (platform::binding_keys()).
struct Label {
    const char* key;   // The settings key, or the pad input's name.
    const char* text;  // What the row shows.
};

// The pad's controls by their settings keys, with the PlayStation pad's names.
constexpr Label kTargetLabels[] = {
    {"bind_cross", "Cross"},
    {"bind_circle", "Circle"},
    {"bind_square", "Square"},
    {"bind_triangle", "Triangle"},
    {"bind_l1", "L1"},
    {"bind_r1", "R1"},
    {"bind_l2", "L2"},
    {"bind_r2", "R2"},
    {"bind_l3", "L3 (left stick click)"},
    {"bind_r3", "R3 (right stick click)"},
    {"bind_start", "Start"},
    {"bind_select", "Select"},
    {"bind_up", "D-pad up"},
    {"bind_down", "D-pad down"},
    {"bind_left", "D-pad left"},
    {"bind_right", "D-pad right"},
    {"bind_lstick_up", "Left stick up"},
    {"bind_lstick_down", "Left stick down"},
    {"bind_lstick_left", "Left stick left"},
    {"bind_lstick_right", "Left stick right"},
    {"bind_rstick_up", "Right stick up"},
    {"bind_rstick_down", "Right stick down"},
    {"bind_rstick_left", "Right stick left"},
    {"bind_rstick_right", "Right stick right"},
};

// The pad inputs' names: by position, with what the common pads print on them.
constexpr Label kInputLabels[] = {
    {"PadSouth", "South (A, Cross)"},
    {"PadEast", "East (B, Circle)"},
    {"PadWest", "West (X, Square)"},
    {"PadNorth", "North (Y, Triangle)"},
    {"PadBack", "Back / Select / Share"},
    {"PadGuide", "Guide / Home"},
    {"PadStart", "Start / Options"},
    {"PadLeftStick", "Left stick click"},
    {"PadRightStick", "Right stick click"},
    {"PadLeftShoulder", "Left shoulder"},
    {"PadRightShoulder", "Right shoulder"},
    {"PadDpadUp", "D-pad up"},
    {"PadDpadDown", "D-pad down"},
    {"PadDpadLeft", "D-pad left"},
    {"PadDpadRight", "D-pad right"},
    {"PadMisc1", "Misc (mic, capture, share)"},
    {"PadRightPaddle1", "Right paddle 1"},
    {"PadLeftPaddle1", "Left paddle 1"},
    {"PadRightPaddle2", "Right paddle 2"},
    {"PadLeftPaddle2", "Left paddle 2"},
    {"PadTouchpad", "Touchpad click"},
    {"PadLeftTrigger", "Left trigger"},
    {"PadRightTrigger", "Right trigger"},
    {"PadLeftStickUp", "Left stick up"},
    {"PadLeftStickDown", "Left stick down"},
    {"PadLeftStickLeft", "Left stick left"},
    {"PadLeftStickRight", "Left stick right"},
    {"PadRightStickUp", "Right stick up"},
    {"PadRightStickDown", "Right stick down"},
    {"PadRightStickLeft", "Right stick left"},
    {"PadRightStickRight", "Right stick right"},
};

// Returns the text `table` gives `key`, or the key itself when the table does not name it.
std::string label_of(const char* key, std::span<const Label> table) {
    // The first row whose key matches.
    for (const Label& l : table) {
        // This row is the key's.
        if (std::string_view(key) == l.key) {
            return l.text;
        }
    }

    return key;
}

// Returns the row's name of pad control `target`.
std::string target_label(int target) {
    return label_of(platform::key_of_target(target), kTargetLabels);
}

// Returns the row's name of the pad input `b`.
std::string input_label(const Binding& b) {
    return label_of(platform::binding_name(b), kInputLabels);
}

// Returns a lone input's name, or a chord's two names joined by " + ", the held one first.
std::string chord_label(const PadChord& chord) {
    // A lone input has nothing held with it.
    if (chord.with.kind == Binding::Kind::None) {
        return input_label(chord.input);
    }

    return input_label(chord.with) + " + " + input_label(chord.input);
}

// Returns the controls file the tab changes: the global one or the running game's.
Scope scope() {
    // The tab's Global switch picks the file.
    return s.controls.global ? Scope::Global : Scope::Game;
}

// Returns the layer of the bindings the tab changes: the file's, or its one player's.
platform::Layer scope_layer() {
    // One player chosen: that player's layer of the file.
    if (s.controls.player >= 0) {
        // The Global switch picks the file.
        return s.controls.global ? platform::Layer::GlobalPlayer : platform::Layer::GamePlayer;
    }

    // Every player: the file's own layer.
    return s.controls.global ? platform::Layer::Global : platform::Layer::Game;
}

// A key as the tab writes it: the player's own (p2.bind_cross) while one player is chosen.
std::string key_for(std::string_view key) {
    // Every player (-1) writes the bare key.
    return s.controls.player >= 0 ? platform::player_prefix(s.controls.player) + std::string(key)
                                  : std::string(key);
}

// Whether the file the tab changes can be written now: not a newer program's, no press awaited.
bool writable(const controls::Store& store) {
    return !store.file(scope()).read_only() && s.controls.capture_target < 0;
}

// The pad inputs a target has now for the player chosen (or every player), wherever they came
// from.
std::vector<PadChord> pad_of(const controls::Store& store, int target) {
    const auto& slot = store.bindings(s.controls.player).slots[static_cast<std::size_t>(target)];

    return {slot.pad.begin(), slot.pad.begin() + slot.pad_count};
}

// Writes `pad` as the target's pad inputs in the tab's file, keeping the keys that file names for
// it (the keyboard is not changed here).
void write_pad(controls::Store& store, int target, const std::vector<PadChord>& pad) {
    const std::string key = key_for(platform::key_of_target(target));
    platform::Bindings::Slot named;

    named.key_count = -1;

    // The keys the file names for the control now, -1 when it names none.
    if (const auto value = store.file(scope()).get(key)) {
        platform::read_binding(key, *value, target, named);
    }

    platform::Bindings::Slot slot;

    // The kept keys and at most kMostOfAKind pad inputs.
    slot.key_count = std::max(named.key_count, 0);
    slot.keys = named.keys;
    slot.pad_count = static_cast<int>(std::min<std::size_t>(pad.size(), platform::kMostOfAKind));
    std::copy_n(pad.begin(), slot.pad_count, slot.pad.begin());
    std::string value = platform::binding_value(slot);

    // Nothing at all would read as "use the default"; the empty value says no pad input instead.
    if (slot.pad_count == 0 && slot.key_count == 0) {
        value = platform::kPadNone;  // no pad input, the keys as they were
    }

    // A file that cannot be written: the tab's line says which.
    if (!store.set(scope(), key, value)) {
        s.controls.message = "Could not write " + store.path(scope()).string();
    }
}

// The other targets a lone pad input presses.
std::vector<int> also_bound(const controls::Store& store, int target, const Binding& input) {
    std::vector<int> out;

    // Every other control, once each.
    for (int t = 0; t < platform::kTargetCount; ++t) {
        // The control itself is no clash.
        if (t == target) {
            continue;
        }

        // Only the same input pressed alone; a chord with it is another press.
        for (const PadChord& chord : pad_of(store, t)) {
            // Listed once, at its first such input.
            if (chord.with.kind == Binding::Kind::None && chord.input == input) {
                out.push_back(t);
                break;
            }
        }
    }

    return out;
}

// Starts waiting for the press to bind to `target` in `mode`, clearing the last line and clash.
void start_capture(platform::Input& input, int target, ControlsMenu::Mode mode) {
    s.controls.capture_target = target;
    s.controls.mode = mode;
    s.controls.message.clear();
    s.controls.clash_target = -1;
    s.controls.capture_since = ImGui::GetTime();
    input.begin_capture();
}

// A press brought by the capture under way: a chord's first waits for its second; the last is
// written as the target's.
void captured(controls::Store& store, platform::Input& input, const Binding& got) {
    ControlsMenu& w = s.controls;

    // A chord's first press is kept and the capture waits again.
    if (w.mode == ControlsMenu::Mode::ChordFirst) {
        w.chord_with = got;
        w.mode = ControlsMenu::Mode::ChordSecond;
        w.capture_since = ImGui::GetTime();
        // The first is held while the second is pressed: only a new press counts.
        input.begin_capture();
        return;
    }

    input.end_capture();
    const int target = w.capture_target;
    const std::string what = target_label(target);

    w.capture_target = -1;
    PadChord chord{got, {}};

    // The second press of a chord is pressed with the first one held.
    if (w.mode == ControlsMenu::Mode::ChordSecond) {
        chord.with = w.chord_with;
    }

    std::vector<PadChord> pad;

    // Adding keeps the control's inputs; replacing starts from none.
    if (w.mode != ControlsMenu::Mode::Replace) {
        pad = pad_of(store, target);
    }

    // An input the control has already is not added twice.
    if (std::find(pad.begin(), pad.end(), chord) == pad.end()) {
        // A full control takes no more, and nothing is written.
        if (pad.size() >= static_cast<std::size_t>(platform::kMostOfAKind)) {
            w.message =
                std::format("{} has {} already, the most it holds", what, platform::kMostOfAKind);
            return;
        }

        pad.push_back(chord);
    }

    write_pad(store, target, pad);
    w.message = std::format("{}: {}", what, chord_label(chord));

    // The press alone on another control too: both would press. Offered to be taken from it.
    if (chord.with.kind == Binding::Kind::None) {
        const std::vector<int> others = also_bound(store, target, chord.input);

        // The first other control is the one offered.
        if (!others.empty()) {
            w.clash_from = target;
            w.clash_target = others.front();
            w.clash_input = chord.input;
        }
    }
}

// A line of the card in `ink`, not pressed.
void line(const std::string& text, ImU32 ink) {
    menu_note(text.c_str(), ink);
}

// A row with a value at its right in the accent's gold (or `ink`): true when pressed.
bool value_row(const std::string& label, const std::string& value, ImU32 ink = 0) {
    // An ink of 0 picks the gold.
    const ImU32 shown = ink != 0 ? ink : ui().gold;

    // The value ends at the row's right, centred on its middle.
    return menu_row(label.c_str(), ui().text, [&](ImDrawList* list, ImVec2 right) {
        const ImVec2 size = ImGui::CalcTextSize(value.c_str());
        list->AddText(ImVec2(right.x - size.x, right.y - size.y * 0.5f), shown, value.c_str());
    });
}

// A row of a control's own (change, add, remove): set in, dimmer than the control's.
bool sub_row(const std::string& label, ImU32 ink) {
    // Six spaces set it in under the control.
    return menu_row(("      " + label).c_str(), ink);
}

// ---- Panels ----

// Returns what the capture of `w` asks for control `what`: a chord's first press, its second, or a
// lone press.
std::string capture_prompt(const ControlsMenu& w, const std::string& what) {
    // A chord's first press, its second, or a lone press.
    if (w.mode == ControlsMenu::Mode::ChordFirst) {
        return std::format("{}: hold the combo's first button", what);
    }

    // The chord's second press, while the first is held.
    if (w.mode == ControlsMenu::Mode::ChordSecond) {
        return std::format("{}: keep {} held, press the second", what, input_label(w.chord_with));
    }

    return std::format("{}: press a button on the controller", what);
}

// Under the control being changed: the press awaited (with Cancel), or a clash to settle.
void capture_rows(controls::Store& store, platform::Input& input) {
    ControlsMenu& w = s.controls;

    // A press awaited: what to press, the seconds left and Cancel.
    if (w.capture_target >= 0) {
        const std::string what = target_label(w.capture_target);

        // Whole seconds left, rounded up (0.99) so the count reaches 0 only at the end.
        const int left = std::max(
            0, static_cast<int>(kCaptureTimeout - (ImGui::GetTime() - w.capture_since) + 0.99)
        );
        line(capture_prompt(w, what), ui().amber);
        line(std::format("The controller is ignored until then. Stops in {} s.", left), ui().dim);

        // Cancel ends the capture with nothing written.
        if (menu_row("Cancel")) {
            input.end_capture();
            w.capture_target = -1;
        }

        note_hover(static_cast<int>(Id::ControlsStatus));
        return;
    }

    // A press another control also has: take it from that one, or keep both.
    if (w.clash_target >= 0) {
        line(
            std::format(
                "{} also presses {}.", input_label(w.clash_input), target_label(w.clash_target)
            ),
            ui().amber
        );

        // The lone input leaves the other control.
        if (menu_row(std::format("Take it from {}", target_label(w.clash_target)).c_str())) {
            std::vector<PadChord> pad = pad_of(store, w.clash_target);

            std::erase(pad, PadChord{w.clash_input, {}});
            write_pad(store, w.clash_target, pad);
            w.clash_target = -1;
        }

        note_hover(static_cast<int>(Id::ControlsStatus));

        // Both controls keep the input; the question goes.
        if (menu_row("Keep both")) {
            w.clash_target = -1;
        }

        note_hover(static_cast<int>(Id::ControlsStatus));
    }
}

// The tab's state at its top: a file it cannot write, or what the last change said.
void status_panel(controls::Store& store) {
    // A newer program's file is read and never written.
    if (store.file(scope()).read_only()) {
        line(
            std::format(
                "{} was written by a newer OpenRAC: read, not changed.",
                store.path(scope()).filename().string()
            ),
            ui().err
        );
    }

    const std::string& said = s.controls.message;

    // No message yet: the usual line.
    line(said.empty() ? "Changes are saved and used at once." : said, ui().soft);
}

// What one control's row and its own rows are drawn from.
struct ControlRow {
    const char* key = nullptr;      // The control's key, from binding_keys().
    int target = 0;                 // The control the key names.
    std::span<const PadChord> pad;  // Its pad inputs; bindings_panel's loop owns them.
    bool can = false;               // The tab's file can be written.
};

// Draws the pad inputs of control `row` right to left from `right` into `list`. `here` puts a dot
// beside them when they are set in the file this tab changes.
void draw_control_inputs(
    ImDrawList* list, ImVec2 right, const controls::Store& store, const ControlRow& row, bool here
) {
    // Right to left: each input, a lone one another control has too marked in amber;
    // a dot when it is set in the file changed here.
    float x = right.x;

    // No pad input: "nothing" in red.
    if (row.pad.empty()) {
        const ImVec2 size = ImGui::CalcTextSize("nothing");

        list->AddText(ImVec2(x - size.x, right.y - size.y * 0.5f), ui().err, "nothing");
        x -= size.x;
    }

    // From the last input back, each one's text left of the one before; " / " between.
    for (std::size_t i = row.pad.size(); i-- > 0;) {
        const bool shared = row.pad[i].with.kind == Binding::Kind::None
                            && !also_bound(store, row.target, row.pad[i].input).empty();
        const std::string text = chord_label(row.pad[i]) + (i + 1 < row.pad.size() ? "  /  " : "");
        const ImVec2 size = ImGui::CalcTextSize(text.c_str());

        list->AddText(
            ImVec2(x - size.x, right.y - size.y * 0.5f),
            shared ? ui().amber : ui().gold,
            text.c_str()
        );
        x -= size.x;
    }

    // A 3 dp dot, 10 dp left of the inputs.
    if (here) {
        list->AddCircleFilled(ImVec2(x - dp(10.0f), right.y), dp(3.0f), ui().brand);
    }
}

// Draws the own rows of open control `row`: Replace, the two Adds, a Remove for each input and the
// Reset, each acting only on a file that can be written.
void control_rows(controls::Store& store, platform::Input& input, const ControlRow& row) {
    // A row that starts a capture in `mode`, while the file can be written.
    const auto act = [&](const char* label, ControlsMenu::Mode mode) {
        // A press starts the capture only on a file that can be written.
        if (sub_row(label, ui().soft) && row.can) {
            start_capture(input, row.target, mode);
        }

        note_hover(static_cast<int>(Id::ControllerBindings));
    };
    act("Replace", ControlsMenu::Mode::Replace);
    act("Add a button", ControlsMenu::Mode::Add);
    act("Add a 2-button combo", ControlsMenu::Mode::ChordFirst);

    // A Remove row for each input.
    for (std::size_t i = 0; i < row.pad.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));

        // Removing it writes the rest.
        if (sub_row("Remove " + chord_label(row.pad[i]), ui().soft) && row.can) {
            std::vector<PadChord> rest(row.pad.begin(), row.pad.end());

            rest.erase(rest.begin() + static_cast<std::ptrdiff_t>(i));
            write_pad(store, row.target, rest);
        }

        note_hover(static_cast<int>(Id::ControllerBindings));
        ImGui::PopID();
    }

    // Only a control the file names has a default to go back to.
    if (store.file(scope()).get(key_for(row.key))) {
        // Erasing the file's key brings back the layer below.
        if (sub_row("Reset to default", ui().soft) && row.can) {
            store.erase(scope(), key_for(row.key));
        }

        note_hover(static_cast<int>(Id::ControllerBindings));
    }
}

// Returns the control that asks a question of `w`: a capture's first, else a clash's control, else
// none (-1).
int asking_target(const ControlsMenu& w) {
    // A capture first, else a clash's control, else none (-1).
    if (w.capture_target >= 0) {
        return w.capture_target;
    }

    // A clash to settle asks under the control it came from.
    if (w.clash_target >= 0) {
        return w.clash_from;
    }

    return -1;
}

// Each of the pad's controls with what presses it; one picked opens its own rows.
void bindings_panel(controls::Store& store, platform::Input& input) {
    ControlsMenu& w = s.controls;
    const bool can = writable(store);

    // One row each control, in binding_keys()' order; the list ends at a null key.
    for (const char* const* key = platform::binding_keys(); *key != nullptr; ++key) {
        const int target = platform::target_of_key(*key);
        const std::vector<PadChord> pad = pad_of(store, target);

        // The control's pad inputs come from the layer this tab changes.
        const bool here =
            store.origins(w.player).pad[static_cast<std::size_t>(target)] == scope_layer();
        const ControlRow row{.key = *key, .target = target, .pad = pad, .can = can};

        ImGui::PushID(target);
        const bool pressed =
            menu_row(target_label(target).c_str(), ui().text, [&](ImDrawList* list, ImVec2 right) {
                draw_control_inputs(list, right, store, row, here);
            });
        note_hover(static_cast<int>(Id::ControllerBindings));

        // A press opens the control's rows, or shuts them when they are open.
        if (pressed) {
            // The open one shuts (-1: none open); another opens.
            w.open_target = w.open_target == target ? -1 : target;
        }

        // The press awaited for this control, or the clash it made, in place of its own rows.
        const int asking = asking_target(w);

        // This control asks: its question; else, when open, its own rows.
        if (asking == target) {
            capture_rows(store, input);
        } else if (w.open_target == target) {
            control_rows(store, input, row);
        }

        ImGui::PopID();
    }
}

// A whole number of the controller's settings, as its choice row shows and moves it.
struct Tuning {
    const char* label = nullptr;  // The row's name.
    std::string key;              // The setting's key in the controls file.
    int value = 0;                // Its value now.
    int low = 0;                  // The lowest value.
    int high = 0;                 // The highest value.
    int step = 1;                 // How far one press moves it.
    Id id = Id::LeftStick;        // The menu item whose help the row shows.
};

// A whole number of the controller's settings, moved in steps of `step` within [low, high].
void tuning_choice(controls::Store& store, const Tuning& tuning) {
    const int value = tuning.value;
    const int low = tuning.low;
    const int high = tuning.high;
    const int by = menu_choice(tuning.label, std::format("{}%", value), value > low, value < high);

    note_hover(static_cast<int>(tuning.id));

    // A step left or right, held within the ends, on a file that can be written.
    if (by != 0 && writable(store)) {
        store.set(
            scope(), tuning.key, std::to_string(std::clamp(value + by * tuning.step, low, high))
        );
    }
}

// Draws the line between the row at `at`, `width` wide, and the row above it, in 16 dp from each
// side, as the card's rows have; the card's first row has none. Counts the row in the card.
void card_rule(ImDrawList* draw, ImVec2 at, float width) {
    // A line between it and the row above, in 16 dp from each side, as the card's rows have.
    if (s.card.rows++ > 0) {
        draw->AddLine(
            ImVec2(at.x + dp(16.0f), at.y), ImVec2(at.x + width - dp(16.0f), at.y), ui().line
        );
    }
}

// Returns the index in `devices` of the chosen player's controller (the first player's for every
// player): the last one of the player, else the first.
std::size_t player_device(const std::vector<platform::Device>& devices) {
    std::size_t shown = 0;

    // The last controller of the player wins; none of the player's leaves the first.
    for (std::size_t d = 0; d < devices.size(); ++d) {
        // This one is the player's (every player, -1, counts as the first).
        if (devices[d].player == std::max(s.controls.player, 0)) {
            shown = d;
        }
    }

    return shown;
}

// The square a stick moves in, with the stick as the controller gives it (grey) and as the game
// reads it after the tuning and the shaping (green), as a row of the card.
void stick_picture(platform::Input& input, int stick, const platform::Bindings& bindings) {
    const auto& devices = input.devices();
    const float size = dp(96.0f);  // The square's side.
    // Without a controller, a row's height saying so; else the square and 10 dp above and below.
    const float height = devices.empty() ? dp(s.menu_row_height) : size + dp(20.0f);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    ImDrawList* draw = ImGui::GetWindowDrawList();

    card_rule(draw, at, width);
    ImGui::Dummy(ImVec2(width, height));

    // The chosen player's controller (the first player's for every player), else the first.
    if (devices.empty()) {
        draw->AddText(
            ImVec2(at.x + dp(16.0f), at.y + height * 0.5f - ImGui::GetFontSize() * 0.5f),
            ui().dim,
            "No controller connected"
        );
        return;
    }

    const std::size_t shown = player_device(devices);
    const platform::PadInputs live = input.read_device(shown);

    draw->AddText(
        ImVec2(at.x + dp(16.0f), at.y + height * 0.5f - ImGui::GetFontSize() * 0.5f),
        ui().soft,
        devices[shown].name.c_str()
    );
    const ImVec2 a(at.x + width - dp(16.0f) - size, at.y + (height - size) * 0.5f);
    const ImVec2 mid(a.x + size * 0.5f, a.y + size * 0.5f);

    // The square with 6 dp corners, and the stick's full reach as a circle of 48 segments.
    draw->AddRect(a, ImVec2(a.x + size, a.y + size), ui().line_strong, dp(6.0f));
    draw->AddCircle(mid, size * 0.5f, ui().line, 48);
    // An axis of the stick, SDL's -32768 to 32767, as about -1 to 1.
    const auto axis = [&](int k) {
        const int index = 2 * stick + k;  // Each stick has two axes, x then y.

        return static_cast<float>(live.axes[static_cast<std::size_t>(index)]) / 32768.0f;
    };
    float x = axis(0);
    float y = axis(1);

    // The place in the square of a stick reading from -1 to 1.
    const auto spot = [&](float px, float py) {
        return ImVec2(mid.x + px * size * 0.5f, mid.y + py * size * 0.5f);
    };
    // The raw reading as a 4 dp grey dot, then the tuned and shaped one in green.
    draw->AddCircleFilled(spot(x, y), dp(4.0f), ui().dim);
    platform::tune_stick(x, y, bindings.tuning.sticks[static_cast<std::size_t>(stick)]);
    platform::StickGate gate;

    platform::shape_stick(x, y, gate);
    draw->AddCircleFilled(spot(x, y), dp(4.0f), kLit);
}

// Draws the three tuning rows of the stick whose tuning is `t` and whose keys name `side`, with
// the help of menu entry `id`.
void stick_tunings(
    controls::Store& store, const platform::StickTuning& t, const char* side, Id id
) {
    // Percents: dead zone 0 to 50, outer edge 50 to 100, sensitivity 25 to 300 in fives.
    tuning_choice(
        store,
        {.label = "Dead zone",
         .key = key_for(std::format("pad_{}_deadzone", side)),
         .value = t.deadzone,
         .low = 0,
         .high = 50,
         .step = 1,
         .id = id}
    );
    tuning_choice(
        store,
        {.label = "Outer edge",
         .key = key_for(std::format("pad_{}_outer", side)),
         .value = t.outer,
         .low = 50,
         .high = 100,
         .step = 1,
         .id = id}
    );
    tuning_choice(
        store,
        {.label = "Sensitivity",
         .key = key_for(std::format("pad_{}_sensitivity", side)),
         .value = t.sensitivity,
         .low = 25,
         .high = 300,
         .step = 5,
         .id = id}
    );
}

// A stick's dead zone, outer edge, sensitivity and inversion, drawn as it reads now.
void stick_panel(controls::Store& store, platform::Input& input, int stick) {
    // Stick 0 is the left one, 1 the right.
    const Id id = stick == 0 ? Id::LeftStick : Id::RightStick;
    const char* side = stick == 0 ? "left" : "right";

    const platform::StickTuning& t =
        store.bindings(s.controls.player).tuning.sticks[static_cast<std::size_t>(stick)];
    ImGui::PushID(stick);
    stick_tunings(store, t, side, id);
    // A switch for one axis's inversion, written as 0 or 1.
    const auto invert = [&](const char* label, const char* name, bool on) {
        // A flip is written as the other value.
        if (menu_switch(label, on) && writable(store)) {
            store.set(scope(), key_for(std::format("pad_{}_{}", side, name)), on ? "0" : "1");
        }

        note_hover(static_cast<int>(id));
    };
    invert("Invert horizontal", "invert_x", t.invert_x);
    invert("Invert vertical", "invert_y", t.invert_y);
    stick_picture(input, stick, store.bindings(s.controls.player));

    // Erasing the stick's keys brings back the layer below.
    if (menu_row("Reset this stick") && writable(store)) {
        // Each of the stick's five settings.
        for (const char* name : {"deadzone", "outer", "sensitivity", "invert_x", "invert_y"}) {
            store.erase(scope(), key_for(std::format("pad_{}_{}", side, name)));
        }
    }

    note_hover(static_cast<int>(id));
    ImGui::PopID();
}

// The controllers connected, each lit while a button is pressed on it, and the player it is.
void connected_panel(platform::Input& input) {
    const auto& devices = input.devices();

    // No controller: a line saying how to get one.
    if (devices.empty()) {
        line("None. Connect one and it shows here.", ui().dim);
        return;
    }

    // A row each controller, in the order input has them.
    for (std::size_t d = 0; d < devices.size(); ++d) {
        const platform::PadInputs now = input.read_device(d);
        bool active = std::any_of(now.buttons.begin(), now.buttons.end(), [](bool b) { return b; });

        // A stick or trigger past about half of SDL's 32767 counts as a press.
        for (const std::int16_t a : now.axes) {
            active = active || a > 16000 || a < -16000;
        }

        // Players count from 1 on the screen; -1 is a controller no player has.
        const std::string who = devices[d].player >= 0
                                    ? std::format("Player {}", devices[d].player + 1)
                                    : std::string("No player");
        ImGui::PushID(static_cast<int>(d));
        menu_row(devices[d].name.c_str(), ui().text, [&](ImDrawList* list, ImVec2 right) {
            const ImVec2 size = ImGui::CalcTextSize(who.c_str());
            list->AddText(
                ImVec2(right.x - size.x, right.y - size.y * 0.5f), ui().gold, who.c_str()
            );
            // A light that shows a press: which controller is which.
            // A 4 dp dot 14 dp left of the player, faded to half while idle.
            list->AddCircleFilled(
                ImVec2(right.x - size.x - dp(14.0f), right.y),
                dp(4.0f),
                active ? kLit : ui_colors::fade(ui().dim, 0.5f)
            );
        });
        note_hover(static_cast<int>(Id::ConnectedControllers));
        ImGui::PopID();
    }
}

// Returns the keyboard's choice in player list `wants`: 0 not this player's, 1 while they have no
// controller, 2 always.
int keyboard_choice(const std::vector<std::string>& wants) {
    // Whether the player's list names `name`.
    const auto has = [&wants](std::string_view name) {
        return std::find(wants.begin(), wants.end(), name) != wants.end();
    };
    // The keyboard: 0 not this player's, 1 while they have no controller, 2 always.
    int keyboard = has(platform::kKeyboardFallback) ? 1 : 0;

    // Always wins over the fallback when the list names both.
    if (has(platform::kKeyboard)) {
        keyboard = 2;
    }

    return keyboard;
}

// Returns the controller chosen in player list `wants`: the first name that is not the keyboard.
std::string chosen_controller(const std::vector<std::string>& wants) {
    // The controller chosen: the first name that is not the keyboard.
    std::string chosen = "none";

    // The first name that is not a keyboard one; "none" when there is none.
    for (const std::string& name : wants) {
        // This name is a controller's.
        if (name != platform::kKeyboard && name != platform::kKeyboardFallback) {
            chosen = name;
            break;
        }
    }

    return chosen;
}

// Returns the Controller row's choices as id and name: the next free one, none, each controller
// connected, and `chosen` when it is not connected.
std::vector<std::pair<std::string, std::string>> controller_choices(
    const platform::Input& input, const std::string& chosen
) {
    std::vector<std::pair<std::string, std::string>> choices = {
        {"auto", "Next free controller"},
        {"none", "No controller"},
    };

    // Then each controller connected, by its id and name.
    for (const platform::Device& device : input.devices()) {
        choices.emplace_back(device.id, device.name);
    }

    // A chosen controller that is not connected stays a choice, so the row can show it.
    if (std::none_of(choices.begin(), choices.end(), [&](const auto& c) {
            return c.first == chosen;
        })) {
        choices.emplace_back(chosen, "A controller not connected now");
    }

    return choices;
}

// Writes player `p`'s list to the global file: the controller first, then the keyboard's name.
// `with_keyboard` is the keyboard's choice of keyboard_choice; a `controller` of "none" names none.
void write_player(controls::Store& store, int p, int with_keyboard, const std::string& controller) {
    std::vector<std::string> names;

    // "none" is written as no controller name.
    if (controller != "none") {
        names.push_back(controller);
    }

    // 1 is the keyboard while there is no controller, 2 the keyboard always.
    if (with_keyboard > 0) {
        names.emplace_back(with_keyboard == 2 ? platform::kKeyboard : platform::kKeyboardFallback);
    }

    store.set(Scope::Global, platform::player_key(p), platform::player_value(names));
}

// A player's controller and keyboard (written to the global file, whichever the tab changes), and
// what the game reads from them now.
void player_panel(controls::Store& store, platform::Input& input, int p) {
    // Player 0 is the first, 1 the second.
    const Id id = p == 0 ? Id::PlayerOne : Id::PlayerTwo;
    const std::vector<std::string> wants = store.players().wants[static_cast<std::size_t>(p)];
    const int keyboard = keyboard_choice(wants);
    const std::string chosen = chosen_controller(wants);

    const std::vector<std::pair<std::string, std::string>> choices =
        controller_choices(input, chosen);
    int at = 0;

    // The choice shown now: the chosen controller's.
    for (std::size_t i = 0; i < choices.size(); ++i) {
        // This choice is the chosen one.
        if (choices[i].first == chosen) {
            at = static_cast<int>(i);
        }
    }

    const bool can = !store.file(Scope::Global).read_only();

    ImGui::PushID(p);
    const int count = static_cast<int>(choices.size());

    // The arrows step through the choices round the ends, on a global file that can be written.
    if (const int by = menu_choice(
            "Controller", choices[static_cast<std::size_t>(at)].second, count > 1, count > 1
        );
        by != 0 && can) {
        write_player(
            store, p, keyboard, choices[static_cast<std::size_t>((at + by + count) % count)].first
        );
    }

    note_hover(static_cast<int>(id));
    // The keyboard's three choices, by the number above.
    static constexpr const char* kKeyboardNames[] = {"No", "If no pad", "Always"};

    // The arrows step between 0 and 2, on a global file that can be written.
    if (const int by =
            menu_choice("Keyboard", kKeyboardNames[keyboard], keyboard > 0, keyboard < 2);
        by != 0 && can) {
        write_player(store, p, std::clamp(keyboard + by, 0, 2), chosen);
    }

    note_hover(static_cast<int>(id));

    // Two share the screen, and this one has the keyboard without the settings saying so.
    if (input.local_players() > 1 && keyboard == 0 && input.keyboard_player() == p) {
        line("On the keyboard until a controller is pressed.", ui().dim);
    }

    ImGui::PopID();
}

// What opens and closes the menu: a key and a controller button (settings.ini's menu_bar_key and
// menu_bar_button, read in debug_overlay.cpp).
void menu_open_panel() {
    const Id id = Id::MenuOpen;

    // A press waits for the next key (debug_overlay.cpp takes it); amber while it waits.
    if (value_row(
            "Key",
            s.menu_key_capture ? std::format("press a key (Esc keeps {})", menu_bar_key_label())
                               : menu_bar_key_label(),
            s.menu_key_capture ? ui().amber : 0
        )) {
        s.menu_key_capture = true;
    }

    note_hover(static_cast<int>(id));

    // A key other than the default offers the default back.
    if (settings::get().menu_bar_key != settings::Settings{}.menu_bar_key) {
        // The default is written and saved.
        if (sub_row("Key back to the default", ui().soft)) {
            settings::get().menu_bar_key = settings::Settings{}.menu_bar_key;
            settings::save();
        }

        note_hover(static_cast<int>(id));
    }

    // A press waits for the next button; amber while it waits.
    if (value_row(
            "Controller button",
            s.menu_button_capture
                ? std::format("press a button (Esc keeps {})", menu_bar_button_label())
                : menu_bar_button_label(),
            s.menu_button_capture ? ui().amber : 0
        )) {
        s.menu_button_capture = true;
    }

    note_hover(static_cast<int>(id));

    // While a button or the chord opens the menu, it can be turned off.
    if (menu_bar_chord() || menu_bar_button() != SDL_GAMEPAD_BUTTON_INVALID) {
        // "none" turns it off.
        if (sub_row("No button", ui().soft)) {
            settings::get().menu_bar_button = "none";
            settings::save();
        }

        note_hover(static_cast<int>(id));
    }

    // A button other than the default offers the default back.
    if (settings::get().menu_bar_button != settings::Settings{}.menu_bar_button) {
        // The default is written and saved.
        if (sub_row("Button back to the default", ui().soft)) {
            settings::get().menu_bar_button = settings::Settings{}.menu_bar_button;
            settings::save();
        }

        note_hover(static_cast<int>(id));
    }
}

// Whether a key of `id` is another shortcut's too.
bool shortcut_clash(shortcuts::Id id) {
    const std::vector<platform::ShortcutKey> mine = shortcuts::keys(id);

    // Every other shortcut's keys against these.
    for (const shortcuts::Shortcut& other : shortcuts::all()) {
        // The shortcut itself is no clash.
        if (other.id == id) {
            continue;
        }

        // One shared key is a clash.
        for (const platform::ShortcutKey& k : shortcuts::keys(other.id)) {
            // This key is one of `id`'s too.
            if (std::find(mine.begin(), mine.end(), k) != mine.end()) {
                return true;
            }
        }
    }

    return false;
}

// The port's shortcuts (frontend/shortcuts.h), by section: a row each, pressed to take the next
// key pressed (debug_overlay.cpp's event, shortcut_capture).
void shortcuts_panel() {
    const Id id = Id::Shortcuts;
    std::string_view section;
    bool changed = false;

    // A row each shortcut, with a line for each section as it starts.
    for (const shortcuts::Shortcut& sc : shortcuts::all()) {
        if (!openrac_online.active && std::string_view(sc.section) == "Multiplayer") {
            continue;
        }
        // A new section starts: its name above its rows.
        if (section != sc.section) {
            section = sc.section;
            line(std::string(section), ui().dim);
        }

        const int index = static_cast<int>(sc.id);
        const bool waiting = s.shortcut_capture == index;
        const std::string label = shortcuts::label(sc.id);

        // While waiting, how to answer; else the keys.
        const std::string value =
            waiting ? std::format("press a key (Esc keeps {}, Delete: none)", label) : label;

        // Amber while waiting or when a key is another's too; a press starts the wait or stops it.
        if (value_row(sc.name, value, waiting || shortcut_clash(sc.id) ? ui().amber : 0)) {
            // A second press stops waiting (-1: none).
            s.shortcut_capture = waiting ? -1 : index;
        }

        note_hover(static_cast<int>(id));
        changed = changed
                  || platform::shortcut_text(shortcuts::keys(sc.id))
                         != platform::shortcut_text(platform::parse_shortcut(sc.defaults));
    }

    // Offered while any shortcut is not its default.
    if (changed && sub_row("Hotkeys back to the defaults", ui().soft)) {
        // Every shortcut, changed or not.
        for (const shortcuts::Shortcut& sc : shortcuts::all()) {
            shortcuts::reset(sc.id);
        }
    }

    note_hover(static_cast<int>(id));
}

// Whether the controller vibrates in this game at all: the game drives its motors (its profile's
// has_rumble), or a loaded mod does (openrac_api.set_motors), and then the vibration settings
// apply to the mod's rumble. A mod may also turn Vibration on itself (openrac_api.menu_option_set).
bool game_has_rumble() {
    return host::game_profile(openrac_game.id).has_rumble() || mods::any_mod_motors()
           || mods::menu_option(menu::option_name(Id::RumbleStrength)) == OPENRAC_MENU_OPTION_ON;
}

// Returns the Vibration row's value: not in a game without it (`enabled` false), off at
// `strength` 0, else the percent.
std::string rumble_value(bool enabled, int strength) {
    // No vibration in the game, off, or the percent.
    if (!enabled) {
        return "Not in this game";
    }

    // A strength of 0 is off.
    if (strength == 0) {
        return "Off";
    }

    return std::format("{}%", strength);
}

// Returns the Reset row's label for the tab's state `w`: the second press's warning, else which
// file is reset.
std::string reset_label(const ControlsMenu& w) {
    // The second press's warning, else which file is reset.
    if (w.confirm_reset) {
        return "Press again to reset";
    }

    // The Global switch picks the file.
    if (w.global) {
        return "Reset every game's controls";
    }

    return "Reset this game's controls";
}

// Sets row `r` of entry `id` when it is one of the tab's own rows (the file, the player and the
// reset), from the tab's state `w` and the controls `store`.
void tab_row(ControlsRow& r, Id id, const ControlsMenu& w, const controls::Store& store) {
    // Each of the tab's rows has its own value.
    // NOLINTNEXTLINE(clang-diagnostic-switch-enum): the default is the rows handled elsewhere
    switch (id) {
        // The file the tab changes.
        case Id::ControlsFile:
            // The Global switch picks the file.
            r.value =
                w.global ? std::string("Every game") : std::format("This game ({})", store.game());
            break;
        // The player the tab changes; -1 is every player, the rest count from 1 on screen.
        case Id::ControlsPlayer:
            r.value =
                w.player < 0 ? std::string("Every player") : std::format("Player {}", w.player + 1);
            break;
        // Shown only while one player is chosen.
        case Id::ControlsPlayerReset:
            r.shown = w.player >= 0;
            r.label = std::format("Player {} as every player", w.player + 1);
            break;
        // Asked once, then the file's name of what is reset.
        case Id::ControlsReset:
            r.label = reset_label(w);
            break;
        // The other rows take their values elsewhere.
        default:
            break;
    }
}

// Sets row `r` of entry `id` when it is one of the controller's rows (the trigger, the face
// buttons, the background and the vibration), from the chosen player's `tuning`.
void pad_row(ControlsRow& r, Id id, const platform::PadTuning& tuning) {
    // Each of the controller's rows has its own value.
    // NOLINTNEXTLINE(clang-diagnostic-switch-enum): the default is the rows handled elsewhere
    switch (id) {
        // The trigger's press point, its 0 to 255 threshold as a rounded percent from 1 to 100.
        case Id::TriggerPoint: {
            const int percent = (static_cast<int>(tuning.trigger_threshold) * 100 + 127) / 255;
            r.value = std::format("{}%", percent);
            r.can_lower = percent > 1;
            r.can_raise = percent < 100;
            break;
        }
        // Face buttons pressed by label or by position.
        case Id::FaceButtons:
            r.value = tuning.face_labels ? "By label (Nintendo pads)" : "By position";
            break;
        // The controller read while the window is in the background.
        case Id::PadBackground:
            r.on = tuning.background;
            break;
        // Vibration in percent, 0 to 200; greyed in a game with none.
        case Id::RumbleStrength:
            r.enabled = game_has_rumble();
            r.value = rumble_value(r.enabled, tuning.rumble.strength);
            r.can_lower = tuning.rumble.strength > 0;
            r.can_raise = tuning.rumble.strength < 200;
            break;
        // The vibration's style.
        case Id::RumbleStyle:
            r.enabled = game_has_rumble();
            // Classic, else Enhanced.
            r.value =
                tuning.rumble.style == platform::RumbleStyle::Classic ? "Classic" : "Enhanced";
            break;
        // The triggers' own motors.
        case Id::RumbleTriggers:
            r.enabled = game_has_rumble();
            r.on = tuning.rumble.triggers;
            break;
        // The phone vibrating too.
        case Id::RumblePhone:
            r.enabled = game_has_rumble();
            r.on = tuning.rumble.phone;
            break;
        // The other rows take their values elsewhere.
        default:
            break;
    }
}

// Does what a press or an arrow `by` does to entry `id` when it is one of the tab's own rows (the
// file, the player and the resets), to the tab's state `w` and the controls `store`.
void tab_act(controls::Store& store, ControlsMenu& w, Id id, int by) {
    // What a press or an arrow does to each of the tab's rows.
    // NOLINTNEXTLINE(clang-diagnostic-switch-enum): the default is the rows handled elsewhere
    switch (id) {
        // The other file; a reset asked for one file is not carried to the other.
        case Id::ControlsFile:
            w.global = !w.global;
            w.confirm_reset = false;
            break;
        // Every player (-1), then each player, round the ends; the open control shuts.
        case Id::ControlsPlayer:
            w.player = (w.player + 1 + by + platform::kPlayers + 1) % (platform::kPlayers + 1) - 1;
            w.open_target = -1;
            break;
        // The chosen player's own controls erased, so they read every player's.
        case Id::ControlsPlayerReset:
            // Only with one player chosen and a file that can be written.
            if (writable(store) && w.player >= 0) {
                store.reset_player(scope(), w.player);
                w.message =
                    std::format("Player {} reads every player's controls again", w.player + 1);
            }

            break;
        // Both players' controller and keyboard choices erased from the global file.
        case Id::PlayersReset:
            // Only when the global file can be written.
            if (!store.file(Scope::Global).read_only()) {
                store.erase(Scope::Global, platform::player_key(0));
                store.erase(Scope::Global, platform::player_key(1));
            }

            break;
        // The first press asks, the second resets the file.
        case Id::ControlsReset:
            // A file that cannot be written is not reset or asked about.
            if (!writable(store)) {
                break;
            }

            // The second press: the file's controls are erased.
            if (w.confirm_reset) {
                store.reset(scope());
                w.message = w.global ? "Every game's controls are the defaults again"
                                     : "This game's controls are those of every game again";
            }

            w.confirm_reset = !w.confirm_reset;
            break;
        // The other rows do not act here.
        default:
            break;
    }
}

// Does what a press or an arrow `by` does to entry `id` when it is one of the controller's rows
// other than the vibration's, from the chosen player's `tuning`, written to the controls `store`.
void pad_act(controls::Store& store, const platform::PadTuning& tuning, Id id, int by) {
    // What a press or an arrow does to each of the controller's rows.
    // NOLINTNEXTLINE(clang-diagnostic-switch-enum): the default is the rows handled elsewhere
    switch (id) {
        // The press point a percent a step, written in percent from 1 to 100.
        case Id::TriggerPoint:
            // Only on a file that can be written.
            if (writable(store)) {
                // The threshold from 0 to 255 as a rounded percent.
                const int percent = (static_cast<int>(tuning.trigger_threshold) * 100 + 127) / 255;

                store.set(
                    scope(),
                    key_for("pad_trigger_threshold"),
                    std::to_string(std::clamp(percent + by, 1, 100))
                );
            }

            break;
        // By label and by position swap.
        case Id::FaceButtons:
            // Only on a file that can be written.
            if (writable(store)) {
                store.set(
                    scope(), key_for("pad_face_buttons"), tuning.face_labels ? "position" : "labels"
                );
            }

            break;
        // The background switch flips.
        case Id::PadBackground:
            // Only on a file that can be written.
            if (writable(store)) {
                store.set(scope(), key_for("pad_background"), tuning.background ? "0" : "1");
            }

            break;
        // The other rows do not act here.
        default:
            break;
    }
}

// Does what a press or an arrow `by` does to entry `id` when it is one of the vibration's rows,
// from the chosen player's `tuning`, written to the controls `store`.
void rumble_act(controls::Store& store, const platform::PadTuning& tuning, Id id, int by) {
    // What a press or an arrow does to each of the vibration's rows.
    // NOLINTNEXTLINE(clang-diagnostic-switch-enum): the default is the rows handled elsewhere
    switch (id) {
        // The strength moves ten percent a step.
        case Id::RumbleStrength:
            // Only on a file that can be written.
            if (writable(store)) {
                // In tens: off, 10% .. 200%.
                const int strength = std::clamp(tuning.rumble.strength + 10 * by, 0, 200);

                store.set(scope(), key_for("pad_rumble"), std::to_string(strength));
            }

            break;
        // Classic and Enhanced swap.
        case Id::RumbleStyle:
            // Only on a file that can be written.
            if (writable(store)) {
                store.set(
                    scope(),
                    key_for("pad_rumble_style"),
                    tuning.rumble.style == platform::RumbleStyle::Classic ? "enhanced" : "classic"
                );
            }

            break;
        // The triggers' motors switch flips.
        case Id::RumbleTriggers:
            // Only on a file that can be written.
            if (writable(store)) {
                store.set(
                    scope(), key_for("pad_rumble_triggers"), tuning.rumble.triggers ? "0" : "1"
                );
            }

            break;
        // The phone's vibration switch flips.
        case Id::RumblePhone:
            // Only on a file that can be written.
            if (writable(store)) {
                store.set(scope(), key_for("pad_rumble_phone"), tuning.rumble.phone ? "0" : "1");
            }

            break;
        // The other rows do not act here.
        default:
            break;
    }
}

}  // namespace

ControlsRow controls_row(Id id) {
    ControlsRow r;
    const controls::Store* store = controls_store();
    const platform::Input* input = frontend::input();

    // No controls store or input yet (still starting): the Controls rows are hidden.
    if (store == nullptr || input == nullptr) {
        r.shown = false;
        return r;
    }

    const ControlsMenu& w = s.controls;
    const platform::PadTuning& tuning = store->bindings(w.player).tuning;

    // Each Controls row's value, and whether it can move or is shown; each id is in one of the two.
    tab_row(r, id, w, *store);
    pad_row(r, id, tuning);

    return r;
}

void controls_act(Id id, int by) {
    controls::Store* store = controls_store();
    const platform::Input* input = frontend::input();

    // No controls store or input yet: nothing to change.
    if (store == nullptr || input == nullptr) {
        return;
    }

    ControlsMenu& w = s.controls;
    const platform::PadTuning& tuning = store->bindings(w.player).tuning;

    // What a press or an arrow does to each Controls row; each id is in one of the three.
    tab_act(*store, w, id, by);
    pad_act(*store, tuning, id, by);
    rumble_act(*store, tuning, id, by);
}

void draw_controls_panel(Id id) {
    // The Files panel needs no controls store.
    if (id == Id::FilePlaces) {
        file_places_panel();
        return;
    }

    controls::Store* store = controls_store();
    platform::Input* input = frontend::input();

    // No controls store or input yet: no panel.
    if (store == nullptr || input == nullptr) {
        return;
    }

    // Each panel by its row's id.
    // NOLINTNEXTLINE(clang-diagnostic-switch-enum): the default is every row with no panel
    switch (id) {
        case Id::ControlsStatus:
            status_panel(*store);
            break;
        case Id::ControllerBindings:
            bindings_panel(*store, *input);
            break;
        case Id::LeftStick:  // stick 0
            stick_panel(*store, *input, 0);
            break;
        case Id::RightStick:  // stick 1
            stick_panel(*store, *input, 1);
            break;
        case Id::ConnectedControllers:
            connected_panel(*input);
            break;
        case Id::PlayerOne:  // player 0
            player_panel(*store, *input, 0);
            break;
        case Id::PlayerTwo:  // player 1
            player_panel(*store, *input, 1);
            break;
        case Id::MenuOpen:
            menu_open_panel();
            break;
        case Id::Shortcuts:
            shortcuts_panel();
            break;
        case Id::KeyboardMouse:
            keyboard_mouse_panel();
            break;
        // The other rows have no panel.
        default:
            break;
    }
}

void controls_frame() {
    platform::Input* input = frontend::input();
    controls::Store* store = controls_store();
    ControlsMenu& w = s.controls;

    // No input or controls store yet: nothing to watch.
    if (input == nullptr || store == nullptr) {
        return;
    }

    // The menu gone, a capture under way ends: the pads are the game's again.
    if (!s.menu_open) {
        // Input may still capture for a capture the tab already ended.
        if (w.capture_target >= 0 || input->capturing()) {
            input->end_capture();
            w.capture_target = -1;
        }

        w.confirm_reset = false;
        s.menu_key_capture = false;
        s.shortcut_capture = -1;
        s.menu_button_capture = false;
        return;
    }

    // No press awaited.
    if (w.capture_target < 0) {
        return;
    }

    input->poll_capture();

    // A press came: it is bound; none for too long: the capture gives up and says so.
    if (const std::optional<Binding> got = input->take_captured()) {
        captured(*store, *input, *got);
    } else if (ImGui::GetTime() - w.capture_since > kCaptureTimeout) {
        controls_cancel_capture();
        w.message = "No press came: nothing was changed";
    }
}

bool controls_capturing() {
    return s.controls.capture_target >= 0;
}

void controls_cancel_capture() {
    // Input may not exist yet; the tab's capture ends anyway.
    if (platform::Input* input = frontend::input()) {
        input->end_capture();
    }

    s.controls.capture_target = -1;
}

}  // namespace openrac::frontend::debug_overlay
