// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The C contract of what the multiplayer menus share, openrac/mp_ui.h: the context holds what the
// server described, and one screen at a time owns the touch and the clipboard.

#include "openrac/mp_ui.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

#include "common/c_boundary.h"
#include "common/log.h"
#include "mpui/description.h"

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
    openrac::mpui::Description description;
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
    float previous_y = 0;
    char paste[801]{};  // Up to 200 UTF-8 input characters.
};

InputOwner input;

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
    input = {};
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
        input.moved = false;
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

using openrac::c_boundary::call;
namespace mpui = openrac::mpui;

extern "C" openrac_mp_ui* openrac_mp_ui_create(void) {
    return call("mp_ui", static_cast<openrac_mp_ui*>(nullptr), [] {
        // Owned by the binding from here; openrac_mp_ui_destroy gives it back.
        return std::make_unique<openrac_mp_ui>().release();
    });
}

extern "C" void openrac_mp_ui_destroy(openrac_mp_ui* ui) {
    if (ui != nullptr && input.ui == ui) {
        openrac_mp_ui_blur();
    }

    // Takes the context back from the binding, which frees it here.
    const std::unique_ptr<openrac_mp_ui> owned(ui);
}

extern "C" int openrac_mp_ui_describe(openrac_mp_ui* ui, const char* json, size_t size) {
    return call("mp_ui", 0, [&] {
        auto description = mpui::parse_description(std::string_view(json, size));

        if (!description) {
            openrac::log::warn("server description: {}", description.error().message);
            return 0;
        }

        ui->description = *std::move(description);
        openrac::log::info(
            "server description: {} revision {}, {} pages",
            ui->description.name,
            ui->description.revision,
            ui->description.screens.size()
        );
        return 1;
    });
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
