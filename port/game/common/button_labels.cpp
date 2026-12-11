// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The button labels of button_labels.h: the table of the pad's buttons and their names, and the
// device and key names now, behind one lock.

#include "button_labels.h"

#include <algorithm>
#include <cstring>
#include <mutex>

#include "key_labels.h"
#include "openrac/openrac_mod.h"

namespace openrac::button_labels {

namespace {

// A pad button: its bit, its icon cell (key_prompts.h's order, -1 none), the game font's character
// for its icon (0 none), and its names on a PlayStation, an Xbox and a Nintendo pad (by place: the
// game's Cross is the bottom button, a Nintendo pad's B).
struct Button {
    // The button's OPENRAC_PAD_* bit.
    std::uint32_t bit;
    // The icon cell, -1 for none.
    int cell;
    // The game font's character for the icon, 0 for none.
    char token;
    // The names on a PlayStation, an Xbox and a Nintendo pad.
    const char* playstation;
    const char* xbox;
    const char* nintendo;
};

// The pad's buttons. Each token is the OPENRAC_UI_* character openrac_mod.h gives that button.
constexpr Button kButtons[] = {
    {OPENRAC_PAD_CROSS, 0, '\x10', "CROSS", "A", "B"},
    {OPENRAC_PAD_SQUARE, 1, '\x13', "SQUARE", "X", "Y"},
    {OPENRAC_PAD_TRIANGLE, 2, '\x12', "TRIANGLE", "Y", "X"},
    {OPENRAC_PAD_CIRCLE, 3, '\x11', "CIRCLE", "B", "A"},
    {OPENRAC_PAD_L1, 4, '\x14', "L1", "LB", "L"},
    {OPENRAC_PAD_L2, 5, '\x16', "L2", "LT", "ZL"},
    {OPENRAC_PAD_R1, 6, '\x15', "R1", "RB", "R"},
    {OPENRAC_PAD_R2, 7, '\x17', "R2", "RT", "ZR"},
    {OPENRAC_PAD_L3, 8, '\x18', "L3", "LS", "LS"},
    {OPENRAC_PAD_R3, 9, '\x19', "R3", "RS", "RS"},
    {OPENRAC_PAD_START, -1, 0, "START", "MENU", "+"},
    {OPENRAC_PAD_SELECT, -1, 0, "SELECT", "VIEW", "-"},
    {OPENRAC_PAD_UP, -1, 0, "UP", "UP", "UP"},
    {OPENRAC_PAD_RIGHT, -1, 0, "RIGHT", "RIGHT", "RIGHT"},
    {OPENRAC_PAD_DOWN, -1, 0, "DOWN", "DOWN", "DOWN"},
    {OPENRAC_PAD_LEFT, -1, 0, "LEFT", "LEFT", "LEFT"},
};

// The first of the game's button tokens and the count of them (OPENRAC_UI_CROSS ...).
constexpr unsigned char kFirstToken = 0x10;
constexpr unsigned char kTokens = 10;
// The tokens of the face buttons, which the overlay's font draws as icons.
constexpr unsigned char kLastFaceToken = 0x13;

// Returns the button with OPENRAC_PAD_* bit `bit`, or nullptr.
const Button* find_bit(std::uint32_t bit) {
    // The table is short, so a scan is enough.
    for (const Button& b : kButtons) {
        // The first button with this bit is the only one.
        if (b.bit == bit) {
            return &b;
        }
    }

    return nullptr;
}

// Returns the button the game font draws with character `token`, or nullptr.
const Button* find_token(unsigned char token) {
    // The table is short, so a scan is enough.
    for (const Button& b : kButtons) {
        // Buttons with no icon have token 0 and never match.
        if (b.token != 0 && static_cast<unsigned char>(b.token) == token) {
            return &b;
        }
    }

    return nullptr;
}

// Returns whether `c` is one of the game's button tokens.
bool is_token(unsigned char c) {
    return c >= kFirstToken && c < kFirstToken + kTokens;
}

// A key's name as the game's icons show it, on one line: "F", "SPACE", "LMB", "NUM 4".
std::string key_text(std::string_view name) {
    std::string out = keys::icon_label(name);

    std::replace(out.begin(), out.end(), '\n', ' ');
    return out;
}

// The device and key names now, guarded by `g_lock`. Set from the window's and game's threads, read
// by any thread.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the labels' free functions carry no state pointer (11.4)
std::mutex g_lock;
Device g_device;
KeyNames g_keys;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

}  // namespace

void set_device(const Device& device) {
    const std::lock_guard<std::mutex> lock(g_lock);

    g_device = device;
}

void set_key_names(const KeyNames& names) {
    const std::lock_guard<std::mutex> lock(g_lock);

    g_keys = names;
}

Device device() {
    const std::lock_guard<std::mutex> lock(g_lock);

    return g_device;
}

std::string label(std::uint32_t button, const Device& device, const KeyNames& keys, int& kind) {
    const Button* b = find_bit(button);

    // A bit that is no single button has no label.
    if (b == nullptr) {
        kind = OPENRAC_HOOK_UNKNOWN;
        return {};
    }

    // On the keyboard, the key the game's icon shows; a button whose icon keeps the game's own
    // (no key presses it here, or the key prompts are off) is the game's.
    if (device.keys) {
        // A cell with no key name keeps the game's icon and falls through to the PlayStation label.
        if (b->cell >= 0 && !keys[static_cast<std::size_t>(b->cell)].empty()) {
            kind = OPENRAC_BUTTONS_KEYS;
            return key_text(keys[static_cast<std::size_t>(b->cell)]);
        }
    } else if (device.pad != Pad::PlayStation) {
        // A lettered pad names its buttons by place, Xbox or Nintendo.
        kind = OPENRAC_BUTTONS_LETTERS;
        return device.pad == Pad::Xbox ? b->xbox : b->nintendo;
    }

    kind = OPENRAC_BUTTONS_PLAYSTATION;

    // A button with an icon gives its font character; the rest give their name.
    return b->token != 0 ? std::string(1, b->token) : std::string(b->playstation);
}

int label_into(std::uint32_t button, char* out, std::uint32_t size) {
    // With no room to write, there is nothing to return but unknown.
    if (out == nullptr || size == 0) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    Device d;
    KeyNames k;

    {
        const std::lock_guard<std::mutex> lock(g_lock);
        d = g_device;
        k = g_keys;
    }
    int kind = OPENRAC_HOOK_UNKNOWN;
    const std::string text = label(button, d, k, kind);

    // A negative kind is OPENRAC_HOOK_UNKNOWN: write an empty label.
    if (kind < 0) {
        out[0] = '\0';
        return kind;
    }

    // Leave room for the closing NUL.
    const std::size_t n = std::min<std::size_t>(text.size(), size - 1u);

    std::memcpy(out, text.data(), n);
    out[n] = '\0';

    return kind;
}

std::string overlay_text(std::string_view text, const Device& device, const KeyNames& keys) {
    std::string out;

    out.reserve(text.size());

    // Each button token is replaced; every other byte is copied.
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        // Only a token byte can name a button.
        const Button* b = is_token(byte) ? find_token(byte) : nullptr;

        // A plain byte, or a token with no button, stays as it is.
        if (b == nullptr) {
            out += c;
            continue;
        }

        int kind = OPENRAC_HOOK_UNKNOWN;
        const std::string one = label(b->bit, device, keys, kind);

        // A key's name is bracketed so it reads apart from the text.
        if (kind == OPENRAC_BUTTONS_KEYS) {
            out += '[' + one + ']';
        } else if (kind == OPENRAC_BUTTONS_PLAYSTATION) {
            // The face buttons' icons are the font's; the shoulders and sticks are named.
            out += byte <= kLastFaceToken ? std::string(1, c) : std::string(b->playstation);
        } else {
            // A lettered pad's label goes in as it is.
            out += one;
        }
    }

    return out;
}

std::string overlay_text(std::string_view text) {
    // Text with no token needs no lock and no copy of the keys.
    if (!has_token(text)) {
        return std::string(text);
    }

    Device d;
    KeyNames k;

    {
        const std::lock_guard<std::mutex> lock(g_lock);
        d = g_device;
        k = g_keys;
    }

    return overlay_text(text, d, k);
}

bool has_token(std::string_view text) {
    // Called here only, on the caller's thread, once per byte.
    return std::any_of(text.begin(), text.end(), [](char c) {
        return is_token(static_cast<unsigned char>(c));
    });
}

}  // namespace openrac::button_labels
