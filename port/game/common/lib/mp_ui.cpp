// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The C contract of the native multiplayer screens, openrac/mp_ui.h, over port/mpui: the context
// holds the description, the tables and the screen open, and a game's skin of C function pointers
// is wrapped as an mpui::Skin for the length of a call.

#include "openrac/mp_ui.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "common/c_boundary.h"
#include "common/log.h"
#include "mpui/description.h"
#include "mpui/model.h"
#include "mpui/screen_view.h"
#include "openrac/game_host.h"
#include "openrac/mp_badges.h"
#include "openrac/mp_tab.h"

#ifdef OPENRAC_HAS_DISC
// main.cpp supplies the same normalized picture coordinates to the input API even
// with no external mods loaded. The standalone menu tests have no frontend.
namespace openrac::mods::detail {
const openrac_input* api_input(void);
}
#endif

static openrac_mp_ui_input_source window_source = nullptr;

extern "C" void openrac_mp_ui_set_input_source(openrac_mp_ui_input_source source) {
    window_source = source;
}

extern "C" const openrac_input* openrac_mp_ui_input(void) {
    if (window_source) {
        if (const auto* input = window_source()) {
            return input;
        }
    }
#ifdef OPENRAC_HAS_DISC
    return openrac::mods::detail::api_input();
#else
    return nullptr;
#endif
}

// The context a binding holds: the C name of the contract, a C++ object behind it.
struct openrac_mp_ui {
    openrac::mpui::Description base;                 // Screens supplied by the binding.
    std::size_t overrides = 0;                       // Server screens precede the inherited ones.
    openrac::mpui::Description description;          // The screens shown.
    openrac::mpui::Model model;                      // The tables the binding fills.
    std::optional<openrac::mpui::ScreenView> view;   // The screen open, if any.
    std::optional<openrac::mpui::ScreenView> modal;  // The modal screen over it, if any.
    openrac::mpui::Rect modal_area;                  // Where modal screens are drawn.
    std::string table;                               // The table being filled.
    std::vector<openrac::mpui::Row> rows;            // Its rows so far.
    std::size_t capacity = 0;                        // Its capacity, 0 when unknown.
    std::string target;                              // The last outcome's target, kept for C.
    bool own_screens = false;                        // The binding shows open: screens itself.
};

namespace {

// One frontend feeds the current game. Never keep references to a replaced
// screen, clipboard allocation or SDL event across calls into the manager.
struct InputOwner {
    openrac_mp_ui* ui = nullptr;
    int overlay = -1;
    std::uint32_t screen = 0;
    bool editing = false;
    std::uint64_t finger = 0;
    openrac_mp_ui_contact contact{};
    bool pending = false;
    bool moved = false;
    bool on_table = false;
    float previous_y = 0;
    char paste[801]{};  // Up to 200 UTF-8 input characters.
};

InputOwner input;

// A modal can open and close between two polls of the underlying screen.
void cancel_input(openrac_mp_ui* ui) {
    if (ui->view) {
        ui->view->cancel_drag();
    }
    if (ui->modal) {
        ui->modal->cancel_drag();
    }
    if (input.ui == ui) {
        input = {};
    }
}

}  // namespace

extern "C" void openrac_mp_ui_bind(openrac_mp_ui* ui, int overlay, uint32_t owner, int editing) {
    if (input.ui != ui || input.overlay != overlay || input.screen != owner
        || input.editing != (editing != 0)) {
        openrac_mp_ui_blur();
        if (ui && owner) {
            input.ui = ui;
            input.screen = owner;
            input.overlay = overlay;
            input.editing = editing != 0;
        }
    }
}

extern "C" void openrac_mp_ui_blur(void) {
    if (input.ui) {
        cancel_input(input.ui);
    }
}

extern "C" int openrac_mp_ui_touch(int overlay, uint64_t finger, int phase, float x, float y) {
    if (!input.ui || overlay != input.overlay) {
        return 0;
    }
    auto& c = input.contact;
    if (phase == OPENRAC_MP_UI_DOWN_TOUCH) {
        if (c.held || input.pending || !(x >= 0 && x < 1 && y >= 0 && y < 1)) {
            return 0;
        }
        input.finger = finger;
        input.moved = input.on_table = false;
        input.previous_y = y;
        c = {x, y, x, y, 1, 1, 0, 0, 0};
    } else if (!c.held || finger != input.finger) {
        return 0;
    } else if (phase == OPENRAC_MP_UI_CANCEL_TOUCH || !std::isfinite(x) || !std::isfinite(y)) {
        c = {};
    } else {
        c.x = std::clamp(x, -1.0f, 2.0f);
        c.y = std::clamp(y, -1.0f, 2.0f);
        const float dx = c.x - c.start_x, dy = c.y - c.start_y;
        // About a third of a line is tap slop. A full line pans one row.
        input.moved |= std::abs(dx) > 0.016f || std::abs(dy) > 0.016f;
        const int rows = static_cast<int>((input.previous_y - c.y) / 0.05f);
        input.previous_y -= static_cast<float>(rows) * 0.05f;
        c.rows += rows;
        if (phase == OPENRAC_MP_UI_UP_TOUCH) {
            c.held = 0;
            c.tap = !input.moved && x >= 0 && x < 1 && y >= 0 && y < 1;
            c.back = dx > 0.22f && std::abs(dy) < 0.05f;
        }
    }
    input.pending = true;
    return 1;
}

extern "C" int openrac_mp_ui_contact_read(
    openrac_mp_ui* ui, uint32_t owner, openrac_mp_ui_contact* out
) {
    if (input.ui != ui || input.screen != owner || (!input.pending && !input.contact.held)) {
        return 0;
    }
    *out = input.contact;
    input.pending = false;
    input.contact.rows = input.contact.tap = input.contact.pressed = input.contact.back = 0;
    return 1;
}

extern "C" int openrac_mp_ui_editing(int overlay) {
    return input.ui && input.overlay == overlay && input.editing;
}

extern "C" void openrac_mp_ui_paste(int overlay, const char* utf8) {
    if (openrac_mp_ui_editing(overlay) && utf8) {
        const auto size = std::min(std::strlen(utf8), sizeof(input.paste) - 1);
        std::memcpy(input.paste, utf8, size);
        input.paste[size] = 0;
    }
}

extern "C" int openrac_mp_ui_take_paste(openrac_mp_ui* ui, uint32_t owner, char* text, int size) {
    if (input.ui != ui || input.screen != owner || !input.paste[0] || size <= 0) {
        return 0;
    }
    const auto length = std::min(std::strlen(input.paste), static_cast<std::size_t>(size - 1));
    std::memcpy(text, input.paste, length);
    text[length] = input.paste[0] = 0;
    return static_cast<int>(length);
}

namespace openrac::mpui {
namespace {

// A game's C skin as the screens draw through it. It holds the C table, which outlives the call it
// was made for.
class CSkin final : public Skin {
public:
    // Wraps `skin`, the binding's for this call.
    explicit CSkin(const openrac_mp_ui_skin& skin) : m_skin(skin) {}

    float line_height() const override { return m_skin.line_height; }

    float text_width(std::string_view text, TextStyle style) const override {
        return m_skin.text_width(m_skin.user, text.data(), text.size(), static_cast<int>(style));
    }

    void text(float x, float y, std::string_view text, TextStyle style) override {
        m_skin.text(m_skin.user, x, y, text.data(), text.size(), static_cast<int>(style));
    }

    void highlight(const Rect& rect) override {
        m_skin.highlight(m_skin.user, rect.x, rect.y, rect.w, rect.h);
    }

    void rect(const Rect& rect, std::uint32_t rgba) override {
        m_skin.rect(m_skin.user, rect.x, rect.y, rect.w, rect.h, rgba);
    }

    void sprite(const Rect& rect, int sprite) override {
        m_skin.sprite(m_skin.user, rect.x, rect.y, rect.w, rect.h, sprite);
    }

    void badge(const Rect& rect, int mark, std::uint32_t ink) override {
        openrac_mp_badge(mark, rect.x + rect.w / 2, rect.y + rect.h / 2, rect.w, ink);
    }

    std::uint32_t colour(PanelPart part) const override {
        return part == PanelPart::FILL ? m_skin.panel_rgba : m_skin.edge_rgba;
    }

    void sound(Sound sound) override { m_skin.sound(m_skin.user, static_cast<int>(sound)); }

private:
    const openrac_mp_ui_skin& m_skin;  // The binding's skin; lives for the call that made this.
};

// The contract's events in the order of mpui::Event, which the header's enumeration follows.
Event event_of(int event) {
    // A number past the last event is none.
    if (event < OPENRAC_MP_UI_NONE || event > OPENRAC_MP_UI_PREVIOUS) {
        return Event::NONE;
    }

    return static_cast<Event>(event);
}

}  // namespace
}  // namespace openrac::mpui

namespace {

// Opens the description's screen `id` as the modal one in `ui`'s modal area. A screen the
// description lacks opens nothing: the action was a server's mistake, logged.
void open_modal(openrac_mp_ui& ui, const std::string& id) {
    const openrac::mpui::ScreenSpec* spec = ui.description.screen(id);

    // The description names a screen it does not describe.
    if (spec == nullptr) {
        openrac::log::warn("multiplayer screens: open:{} names no screen", id);
        return;
    }

    cancel_input(&ui);
    ui.modal.emplace(*spec, ui.modal_area, openrac::mpui::Mode::MODAL);
}

}  // namespace

using openrac::c_boundary::call;
namespace mpui = openrac::mpui;

extern "C" openrac_mp_ui* openrac_mp_ui_create(void) {
    return call("mp_ui", static_cast<openrac_mp_ui*>(nullptr), [] {
        // Owned by the binding from here; openrac_mp_ui_destroy gives it back.
        return std::make_unique<openrac_mp_ui>().release();
    });
}

extern "C" void openrac_mp_ui_destroy(openrac_mp_ui* ui) {
    if (ui) {
        openrac_mp_ui_close(ui);
    }
    // Takes the context back from the binding, which frees it here.
    const std::unique_ptr<openrac_mp_ui> owned(ui);
}

namespace {

// Parses a description and puts it in force: in place of the one in force, or over it (over), where
// the screens the new one leaves out stay the binding's own, after the server's. A refused
// description leaves the one in force, so the screens never go half drawn.
int put_description(openrac_mp_ui* ui, const char* json, size_t size, bool over) {
    openrac::Result<mpui::Description> description =
        mpui::parse_description(std::string_view(json, size));

    if (!description) {
        openrac::log::warn("multiplayer screens: {}", description.error().message);
        return 0;
    }

    mpui::Description next = std::move(description.value());
    std::size_t kept = 0;

    if (over) {
        for (const mpui::ScreenSpec& screen : ui->base.screens) {
            // A screen the new one describes is the new one's.
            if (next.screen(screen.id) == nullptr) {
                next.screens.push_back(screen);
                ++kept;
            }
        }
    }

    // Every update overlays the same binding. Finish all allocations before replacing live views.
    if (!over) {
        mpui::Description base = next;
        ui->base = std::move(base);
    }

    ui->overrides = over ? next.screens.size() - kept : 0;
    ui->description = std::move(next);
    openrac_mp_ui_close(ui);
    openrac::log::info(
        "multiplayer screens: description {} revision {}, {} screens ({} kept)",
        ui->description.name,
        ui->description.revision,
        ui->description.screens.size(),
        kept
    );
    return 1;
}

}  // namespace

extern "C" int openrac_mp_ui_describe(openrac_mp_ui* ui, const char* json, size_t size) {
    return call("mp_ui", 0, [&] { return put_description(ui, json, size, false); });
}

extern "C" int openrac_mp_ui_describe_over(openrac_mp_ui* ui, const char* json, size_t size) {
    return call("mp_ui", 0, [&] { return put_description(ui, json, size, true); });
}

extern "C" int openrac_mp_ui_overrides(openrac_mp_ui* ui, const char* id) {
    for (std::size_t i = 0; i < ui->overrides; ++i) {
        if (ui->description.screens[i].id == id) {
            return 1;
        }
    }

    return 0;
}

extern "C" const char* openrac_mp_ui_navigation(openrac_mp_ui* ui, const char* surface, int index) {
    const auto& navigation = ui->description.navigation;
    const auto order = navigation.find(surface);
    if (order == navigation.end() || index < 0
        || static_cast<std::size_t>(index) >= order->second.size()) {
        return nullptr;
    }
    return order->second[static_cast<std::size_t>(index)].c_str();
}

extern "C" const char* openrac_mp_ui_text(openrac_mp_ui* ui, int n) {
    // The message of the day first, then the announcements; nothing past them.
    if (n == 0) {
        return ui->description.motd.c_str();
    }

    const std::vector<std::string>& lines = ui->description.announcements;
    return n > 0 && static_cast<std::size_t>(n) <= lines.size()
               ? lines[static_cast<std::size_t>(n) - 1].c_str()
               : nullptr;
}

extern "C" int openrac_mp_ui_max_players(openrac_mp_ui* ui, int fallback) {
    return ui->description.max_players > 0 ? ui->description.max_players : fallback;
}

extern "C" int openrac_mp_ui_open(
    openrac_mp_ui* ui, const char* id, float x, float y, float w, float h, int mode
) {
    return call("mp_ui", 0, [&] {
        openrac_mp_ui_close(ui);
        const auto& description = mode == OPENRAC_MP_UI_BASE_OVERLAY ? ui->base : ui->description;
        const mpui::ScreenSpec* spec = description.screen(id);

        // A screen the description leaves out stays the game's own.
        if (spec == nullptr) {
            return 0;
        }

        const mpui::Mode view_mode =
            mode == OPENRAC_MP_UI_MODAL ? mpui::Mode::MODAL : mpui::Mode::OVERLAY;
        ui->view.emplace(*spec, mpui::Rect{x, y, w, h}, view_mode);
        return 1;
    });
}

extern "C" void openrac_mp_ui_close(openrac_mp_ui* ui) {
    cancel_input(ui);
    ui->modal.reset();
    ui->view.reset();
}

extern "C" const char* openrac_mp_ui_current(openrac_mp_ui* ui) {
    return ui->view ? ui->view->spec().id.c_str() : "";
}

extern "C" void openrac_mp_ui_table_begin(openrac_mp_ui* ui, const char* name) {
    call("mp_ui", [&] {
        ui->table = name;
        ui->rows.clear();
        ui->capacity = 0;
    });
}

extern "C" void openrac_mp_ui_table_row(openrac_mp_ui* ui, uint32_t key, int enabled) {
    call("mp_ui", [&] { ui->rows.push_back(mpui::Row{key, enabled != 0, {}}); });
}

extern "C" void openrac_mp_ui_table_mark(openrac_mp_ui* ui, uint32_t accent, int local) {
    if (!ui->rows.empty()) {
        ui->rows.back().accent = accent;
        ui->rows.back().local = local != 0;
    }
}

extern "C" void openrac_mp_ui_heading(openrac_mp_ui* ui, const char* field, const char* text) {
    call("mp_ui", [&] {
        if (ui->view) {
            ui->view->set_heading(field, text);
        }
    });
}

extern "C" void openrac_mp_ui_table_cell(openrac_mp_ui* ui, const char* field, const char* text) {
    call("mp_ui", [&] {
        // A cell before any row has no row to go in.
        if (!ui->rows.empty()) {
            ui->rows.back().cells.insert_or_assign(std::string(field), std::string(text));
        }
    });
}

namespace {

// Results retain their original account. A new occupant of that seat cannot inherit its card.
void mark_players(openrac_mp_ui& ui) {
    const bool results = ui.table == "scores";
    if (!openrac_online.active || (!results && ui.table != "players")) {
        return;
    }
    std::size_t seat = 0;
    for (auto& row : ui.rows) {
        const auto team = row.cell("team");
        if (team.size() == 1 && team[0] >= '1' && team[0] <= '8') {
            row.team = team[0] - '1';
            if (!row.accent) {
                row.accent = mpui_team_ink(row.team);
            }
        }
        int session = 0;
        if (results) {
            if (row.key >= std::size(openrac_online.results)) {
                continue;
            }
            session = openrac_online.results[row.key].session;
        } else if (openrac_online.tab && openrac_online.tab->staging_player) {
            session = openrac_online.tab->staging_player(static_cast<int>(seat++));
        } else {
            // Staging emits occupied slots in slot order, then the reservations.
            while (seat < std::size(openrac_online.seats) && !openrac_online.seats[seat].session) {
                ++seat;
            }
            if (seat == std::size(openrac_online.seats)) {
                break;
            }
            session = openrac_online.seats[seat++].session;
        }
        if (!session) {
            continue;
        }
        for (int i = 0; i < openrac_online.count; ++i) {
            const auto& player = openrac_online.members[i];
            if (player.session != session
                || (results && openrac_online.results[row.key].account != player.account)) {
                continue;
            }
            const auto& card = player.card;
            const auto marks = mpui_marks(card.visibility, card.platform, card.input, card.other);
            row.local |= session == openrac_online.session;
            row.platform = marks.platform;
            row.input = marks.input;
            row.device = marks.label;
            if (player.speaking) {
                row.voice = MPUI_TALKING;
            } else if (openrac_online.voice_mute && openrac_online.voice_mute(&player, 0)) {
                row.voice = MPUI_QUIET;
            }
            break;
        }
    }
}

}  // namespace

extern "C" void openrac_mp_ui_table_end(openrac_mp_ui* ui) {
    call("mp_ui", [&] {
        mpui::Table& table = ui->model.table(ui->table);
        // A join or departure can replace the row during a finger press.
        // Keep pad focus by key, but never tap a different game or player.
        if (input.ui == ui && input.on_table && input.contact.held && ui->view) {
            const auto row = ui->view->cursor();
            if (row >= table.rows().size() || row >= ui->rows.size()
                || ui->rows[row].key != table.rows()[row].key
                || ui->rows[row].enabled != table.rows()[row].enabled) {
                input.moved = true;
            }
        }
        mark_players(*ui);
        table.set_rows(std::move(ui->rows));
        table.set_capacity(ui->capacity);
    });
}

extern "C" void openrac_mp_ui_table_capacity(openrac_mp_ui* ui, int capacity) {
    call("mp_ui", [&] { ui->capacity = capacity > 0 ? static_cast<std::size_t>(capacity) : 0; });
}

extern "C" void openrac_mp_ui_event(
    openrac_mp_ui* ui, const openrac_mp_ui_skin* skin, int event, openrac_mp_ui_outcome* out
) {
    *out = openrac_mp_ui_outcome{0, OPENRAC_MP_UI_ACTION_NONE, "", 0, 0, 0};
    call("mp_ui", [&] {
        // A modal screen takes the event first; with none open, the screen over the game's.
        std::optional<mpui::ScreenView>& target = ui->modal ? ui->modal : ui->view;

        // With no screen open every event is the game's.
        if (!target) {
            return;
        }

        mpui::CSkin wrapped(*skin);
        const mpui::Outcome outcome = target->handle(mpui::event_of(event), ui->model, wrapped);
        mpui::Action action = outcome.action;

        // Back on a modal screen closes it; the game's screen under it never sees the press.
        if (ui->modal && action.kind == mpui::ActionKind::BACK) {
            cancel_input(ui);
            ui->modal.reset();
            action = {};
        }

        // An open: action shows its screen modally, when the description has it, unless the
        // binding shows it in its game's own forms: then the action is the binding's.
        if (action.kind == mpui::ActionKind::OPEN && !ui->own_screens) {
            open_modal(*ui, action.target);
            action = {};
        }

        ui->target = action.target;
        *out = openrac_mp_ui_outcome{
            outcome.consumed ? 1 : 0,
            static_cast<int>(action.kind),
            ui->target.c_str(),
            outcome.row_key,
            static_cast<int>(outcome.row),
            outcome.value
        };
    });
}

extern "C" void openrac_mp_ui_own_screens(openrac_mp_ui* ui, int own) {
    ui->own_screens = own != 0;
}

namespace {

// Item `n` of the description's screen `id`, or null.
const mpui::Item* screen_item(const openrac_mp_ui* ui, const char* id, int n) {
    const mpui::ScreenSpec* spec = ui->description.screen(id);

    // No such screen, or no such item on it.
    if (spec == nullptr || n < 0 || static_cast<std::size_t>(n) >= spec->items.size()) {
        return nullptr;
    }

    return &spec->items[static_cast<std::size_t>(n)];
}

}  // namespace

extern "C" const char* openrac_mp_ui_screen_title(openrac_mp_ui* ui, const char* id) {
    const mpui::ScreenSpec* spec = ui->description.screen(id);

    return spec != nullptr ? spec->title.c_str() : nullptr;
}

extern "C" int openrac_mp_ui_screen_item(
    openrac_mp_ui* ui, const char* id, int n, openrac_mp_ui_item* out
) {
    const mpui::Item* item = screen_item(ui, id, n);

    // Past the last item: nothing to read.
    if (item == nullptr) {
        return 0;
    }

    *out = openrac_mp_ui_item{
        static_cast<int>(item->kind),
        item->label.c_str(),
        static_cast<int>(item->action.kind),
        item->action.target.c_str(),
        static_cast<int>(item->choices.size()),
        item->value
    };
    return 1;
}

extern "C" const char* openrac_mp_ui_screen_choice(
    openrac_mp_ui* ui, const char* id, int n, int c
) {
    const mpui::Item* item = screen_item(ui, id, n);

    // Not a choice, or past its last value.
    if (item == nullptr || c < 0 || static_cast<std::size_t>(c) >= item->choices.size()) {
        return nullptr;
    }

    return item->choices[static_cast<std::size_t>(c)].c_str();
}

extern "C" void openrac_mp_ui_set_modal_area(
    openrac_mp_ui* ui, float x, float y, float w, float h
) {
    ui->modal_area = mpui::Rect{x, y, w, h};
}

extern "C" void openrac_mp_ui_notice(openrac_mp_ui* ui, const char* text) {
    call("mp_ui", [&] {
        cancel_input(ui);
        ui->modal.emplace(mpui::notice_screen(text), ui->modal_area, mpui::Mode::MODAL);
    });
}

extern "C" int openrac_mp_ui_modal(openrac_mp_ui* ui) {
    return ui->modal ? 1 : 0;
}

extern "C" void openrac_mp_ui_dismiss(openrac_mp_ui* ui) {
    cancel_input(ui);
    ui->modal.reset();
}

extern "C" int openrac_mp_ui_dialog(
    openrac_mp_ui* ui, const char* title, const openrac_mp_ui_control* controls, int count
) {
    return call("mp_ui", 0, [&] {
        mpui::ScreenSpec spec;
        spec.title = title;
        for (int n = 0; n < count; ++n) {
            const auto& control = controls[n];
            mpui::Item item;
            item.label = control.label;
            item.kind = mpui::ItemKind::BUTTON;
            if (control.action == nullptr) {
                item.action.kind = mpui::ActionKind::BACK;
            } else {
                item.action = {mpui::ActionKind::GAME, control.action};
                item.key = control.action;
            }
            if (control.count > 0) {
                if (control.value < 0 || control.value >= control.count || !control.choices) {
                    return 0;
                }
                item.kind = mpui::ItemKind::CHOICE;
                item.value = control.value;
                item.choices.assign(control.choices, control.choices + control.count);
            }
            spec.items.push_back(std::move(item));
        }
        cancel_input(ui);
        ui->modal.emplace(std::move(spec), ui->modal_area, mpui::Mode::MODAL);
        return 1;
    });
}

extern "C" int openrac_mp_ui_open_modal(openrac_mp_ui* ui, const char* id) {
    return call("mp_ui", 0, [&] {
        // A screen the description leaves out opens nothing.
        if (ui->description.screen(id) == nullptr) {
            return 0;
        }

        open_modal(*ui, id);
        return 1;
    });
}

extern "C" void openrac_mp_ui_set_value(openrac_mp_ui* ui, const char* key, int value) {
    call("mp_ui", [&] {
        // Both screens may carry it.
        for (std::optional<mpui::ScreenView>* view : {&ui->view, &ui->modal}) {
            // A screen that is not open has nothing to set.
            if (*view) {
                (*view)->set_value(key, value);
            }
        }
    });
}

extern "C" void openrac_mp_ui_set_text(openrac_mp_ui* ui, const char* key, const char* text) {
    call("mp_ui", [&] {
        // Both screens may carry it.
        for (std::optional<mpui::ScreenView>* view : {&ui->view, &ui->modal}) {
            // A screen that is not open has nothing to set.
            if (*view) {
                (*view)->set_text(key, text);
            }
        }
    });
}

extern "C" void openrac_mp_ui_set_active(openrac_mp_ui* ui, int active) {
    // Only an open screen has a cursor to show or hide.
    if (ui->view) {
        ui->view->set_active(active != 0);
    }
}

extern "C" void openrac_mp_ui_enter(openrac_mp_ui* ui, int from_top) {
    call("mp_ui", [&] {
        // Only an open screen takes the cursor.
        if (ui->view) {
            ui->view->enter(from_top != 0, ui->model);
        }
    });
}

extern "C" int openrac_mp_ui_select_row(openrac_mp_ui* ui, uint32_t key) {
    return call("mp_ui", 0, [&] {
        return ui->view && ui->view->select_row(key, ui->model) ? 1 : 0;
    });
}

extern "C" void openrac_mp_ui_set_wrap(openrac_mp_ui* ui, int wrap) {
    if (ui->view) {
        ui->view->set_wrap(wrap != 0);
    }
}

extern "C" int openrac_mp_ui_scroll(
    openrac_mp_ui* ui, const openrac_mp_ui_skin* skin, float x, float y, int rows
) {
    return call("mp_ui", 0, [&] {
        auto& target = ui->modal ? ui->modal : ui->view;
        mpui::CSkin wrapped(*skin);
        return target && target->scroll(x, y, rows, ui->model, wrapped) ? 1 : 0;
    });
}

extern "C" int openrac_mp_ui_fits(openrac_mp_ui* ui, const openrac_mp_ui_skin* skin) {
    return call("mp_ui", 0, [&] {
        return ui->view && ui->view->fits(mpui::CSkin(*skin), ui->model) ? 1 : 0;
    });
}

extern "C" int openrac_mp_ui_drag(
    openrac_mp_ui* ui, const openrac_mp_ui_skin* skin, float x, float y, int pressed, int held
) {
    return call("mp_ui", 0, [&] {
        mpui::CSkin wrapped(*skin);
        auto& target = ui->modal ? ui->modal : ui->view;
        return target && target->drag(x, y, pressed, held, ui->model, wrapped) ? 1 : 0;
    });
}

extern "C" int openrac_mp_ui_point(
    openrac_mp_ui* ui, const openrac_mp_ui_skin* skin, float x, float y
) {
    return call("mp_ui", 0, [&] {
        auto& target = ui->modal ? ui->modal : ui->view;
        mpui::CSkin wrapped(*skin);
        const int event = target ? static_cast<int>(target->point(x, y, ui->model, wrapped)) : 0;
        if (input.ui == ui && input.contact.held && !ui->modal && event == OPENRAC_MP_UI_CROSS) {
            input.on_table = target->spec().items[target->focus()].kind == mpui::ItemKind::TABLE;
        }
        return event;
    });
}

extern "C" int openrac_mp_ui_prepare(openrac_mp_ui* ui, const openrac_mp_ui_skin* skin) {
    return call("mp_ui", 0, [&] {
        mpui::CSkin wrapped(*skin);
        return ui->view ? static_cast<int>(ui->view->prepare(wrapped, ui->model)) : 0;
    });
}

extern "C" void openrac_mp_ui_draw(openrac_mp_ui* ui, const openrac_mp_ui_skin* skin) {
    call("mp_ui", [&] {
        mpui::CSkin wrapped(*skin);

        // The screen over the game's, then a modal one over both.
        if (ui->view) {
            skin->layer(skin->user, 0);
            ui->view->draw(wrapped, ui->model);
        }

        // The modal screen brings its own panel.
        if (ui->modal) {
            skin->layer(skin->user, 1);
            ui->modal->draw(wrapped, ui->model);
        }
    });
}

extern "C" int openrac_mp_ui_cursor(openrac_mp_ui* ui) {
    return ui->view ? static_cast<int>(ui->view->cursor()) : 0;
}

extern "C" int openrac_mp_ui_first_row(openrac_mp_ui* ui) {
    return ui->view ? static_cast<int>(ui->view->first_row()) : 0;
}
