// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Key prompts (game/common/key_prompts.h) on fonts made here: found through the bank and table,
// painted as the game's shoulder tabs with their letters taken out, put back byte for byte, left
// alone when the game reloads them, and refused when the tabs are not ones it knows. Key labels (key_labels.h) too.
// The tests at the end are characterisation tests: their hashes pin the pictures paint() makes
// today, copied from a run before a refactor, so a change of one texel fails.
// The other expected values come from the made-up fonts each test builds and the key names.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "game/common/key_labels.h"
#include "game/common/key_prompts.h"
#include "key_prompts_fonts.h"
#include "openrac/keys.h"
#include "polaris/assets/textures/sharp_cells.h"

namespace {

// Prints the failed check's place and text and ends the test when `ok` is false.
void check_or_stop(bool ok, const char* file, int line, const char* text) {
    // The first failed check ends the run: the checks after it build on what it checked.
    if (!ok) {
        std::fprintf(stderr, "%s:%d: CHECK(%s)\n", file, line, text);
        std::exit(1);
    }
}

}  // namespace

// This file's own check: unlike the one of tests/check.h, the first failure ends the test.
#define CHECK(c) check_or_stop(static_cast<bool>(c), __FILE__, __LINE__, #c)

namespace kp = openrac::key_prompts;

namespace {

// A made-up game memory: its size, the word that holds the font bank's address, the font table and
// the bank itself.
constexpr std::uint32_t kRam = 0x100000;
constexpr std::uint32_t kBankWord = 0x100;
constexpr std::uint32_t kTable = 0x200;
constexpr std::uint32_t kBank = 0x10000;

// Writes the 16-bit value `v` at byte `a` of the game memory `m`.
void put16(std::vector<std::uint8_t>& m, std::uint32_t a, std::uint16_t v) {
    std::memcpy(m.data() + a, &v, 2);
}

// Three fonts and their palette: texels use entries 0..`used`-1, entry 0 clear.
std::vector<std::uint8_t> game_memory(int fonts, int used, bool tabs = true) {
    std::vector<std::uint8_t> m(kRam);

    std::memcpy(m.data() + kBankWord, &kBank, 4);
    const std::uint16_t clut = (3 * kp::kFontBytes) / 16;

    // Each font: its table record, its texels and its tabs.
    for (int f = 0; f < fonts; ++f) {
        const std::uint32_t record = kTable + 16u * static_cast<std::uint32_t>(f + 1);

        put16(m, record + 8, static_cast<std::uint16_t>(f * kp::kFontBytes / 16));
        put16(m, record + 0xA, clut);

        // Every texel an entry below `used`.
        for (std::uint32_t i = 0; i < kp::kFontBytes; ++i) {
            m[kBank + f * kp::kFontBytes + i] = static_cast<std::uint8_t>((i * 7u + f) % used);
        }

        // The shoulder tabs, when asked.
        if (tabs) {
            draw_tabs(m.data() + kBank + static_cast<std::size_t>(f) * kp::kFontBytes);
        }
    }

    // Each palette entry: grey i, entry 0 clear.
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint8_t* e = m.data() + kBank + std::size_t{clut} * 16u + std::size_t{i} * 4u;

        e[0] = e[1] = e[2] = static_cast<std::uint8_t>(i);
        e[3] = i == 0 ? 0 : 0x80;
    }

    return m;
}

// Checks the menu and icon names of keys, and the layout's names for letter keys.
void labels() {
    using openrac::keys::icon_label;
    using openrac::keys::menu_label;
    CHECK(menu_label("KeyW") == "W");
    CHECK(menu_label("Digit4") == "4");
    CHECK(menu_label("MouseLeft") == "Left click");
    CHECK(menu_label("Numpad4") == "Num 4");
    CHECK(menu_label("F5") == "F5");
    CHECK(icon_label("KeyW") == "W");
    CHECK(icon_label("Space") == "SPACE");
    CHECK(icon_label("MouseLeft") == "LMB");
    CHECK(icon_label("Numpad4") == "NUM\n4");
    CHECK(icon_label("NumpadEnter") == "NUM\nENTER");
    CHECK(icon_label("Semicolon") == ";");
    CHECK(icon_label("F12") == "F12");
    CHECK(menu_label("PageDown") == "Page Down");
    using openrac::keys::move_label;
    CHECK(move_label({"KeyW", "KeyA", "KeyS", "KeyD"}) == "WASD");
    CHECK(move_label({"ArrowUp", "ArrowLeft", "ArrowDown", "ArrowRight"}) == "MOVE");

    // The letters and signs named as the player's layout prints them (AZERTY here: the key right of
    // Tab prints A, W's place Z, A's place Q, the semicolon's M); the digits by their number; a key
    // the layout says nothing of, by place; and by place again once no layout is set.
    openrac::keys::set_layout([](int usage) -> char {
        // The layout's character for each HID usage.
        switch (usage) {
            case 20:
                return 'A';
            case 26:
                return 'Z';
            case 4:
                return 'Q';
            case 51:
                return 'M';
            case 30:
                return '&';
            default:
                return '\0';
        }
    });
    CHECK(menu_label("KeyQ") == "A" && icon_label("KeyW") == "Z");
    CHECK(menu_label("Semicolon") == "M" && menu_label("Digit1") == "1");
    CHECK(menu_label("KeyE") == "E");
    CHECK(move_label({"KeyW", "KeyA", "KeyS", "KeyD"}) == "ZQSD");
    openrac::keys::set_layout(nullptr);
    CHECK(menu_label("KeyQ") == "Q");
}

// Every sign key, the last of the list too, is named by the layout; a movement key with a longer
// name makes the four keys "MOVE" (key_labels.h named_by_layout and move_label).
void test_layout_signs_and_mixed_movement_keys() {
    using openrac::keys::menu_label;
    using openrac::keys::move_label;
    // 56 is the slash key's HID usage, 45 the minus key's.
    openrac::keys::set_layout([](int usage) -> char {
        // Only the two keys print a character here.
        switch (usage) {
            case 56:
                return '!';
            case 45:
                return ')';
            default:
                return '\0';
        }
    });
    CHECK(menu_label("Slash") == "!" && menu_label("Minus") == ")");
    openrac::keys::set_layout(nullptr);
    CHECK(move_label({"KeyW", "KeyA", "KeyS", "ArrowRight"}) == "MOVE");
}

// Checks that the fonts, their bank and their palette are found, and refused when missing.
void find() {
    std::vector<std::uint8_t> m = game_memory(3, 64);
    kp::Fonts f;

    CHECK(kp::find_fonts(m.data(), kRam, kBankWord, kTable, f));
    CHECK(f.count == 3);
    CHECK(f.font[0] == m.data() + kBank);
    CHECK(f.palette == m.data() + kBank + std::size_t{3} * kp::kFontBytes);

    // The title's menus: no third font.
    std::vector<std::uint8_t> two = game_memory(2, 64);

    CHECK(kp::find_fonts(two.data(), kRam, kBankWord, kTable, f));
    CHECK(f.count == 2);

    // No bank, a bank past memory, a palette that differs between fonts: none.
    std::vector<std::uint8_t> none(kRam);

    CHECK(!kp::find_fonts(none.data(), kRam, kBankWord, kTable, f));
    std::vector<std::uint8_t> far = game_memory(3, 64);
    const std::uint32_t past = kRam;

    std::memcpy(far.data() + kBankWord, &past, 4);
    CHECK(!kp::find_fonts(far.data(), kRam, kBankWord, kTable, f));
    std::vector<std::uint8_t> odd = game_memory(3, 64);

    put16(odd, kTable + 32 + 0xA, 1);
    CHECK(!kp::find_fonts(odd.data(), kRam, kBankWord, kTable, f));
    CHECK(!kp::find_fonts(nullptr, kRam, kBankWord, kTable, f));
}

// Checks that painted tabs change the fonts, and that empty labels put back the game's bytes.
void paint_and_restore() {
    std::vector<std::uint8_t> m = game_memory(3, 64);
    const std::vector<std::uint8_t> before = m;
    kp::Fonts f;

    CHECK(kp::find_fonts(m.data(), kRam, kBankWord, kTable, f));

    kp::Labels l{};

    l[kp::kCross] = "Space";
    l[kp::kCircle] = "MouseLeft";
    kp::Painter p;

    p.update(f, l);
    CHECK(p.painted());
    CHECK(m != before);

    // Only the Cross and Circle cells changed.
    for (int font = 0; font < 3; ++font) {
        // Each row of the font.
        for (std::uint32_t v = 0; v < 128; ++v) {
            // Each texel of the row.
            for (std::uint32_t u = 0; u < 256; ++u) {
                const std::uint32_t a = kBank + font * kp::kFontBytes + v * 256 + u;
                const bool cell = v >= 96 && v < 112 && (u / 24 == 0 || u / 24 == 3) && u < 192;

                // A texel outside the two cells keeps its byte.
                CHECK(cell || m[a] == before[a]);
            }
        }
    }

    // The palette is the game's.
    const std::uint32_t clut = kBank + 3 * kp::kFontBytes;

    CHECK(std::memcmp(&m[clut], &before[clut], kp::kPaletteBytes) == 0);
    const std::uint32_t after = kp::hash(f);

    // The same labels again: nothing more to do.
    p.update(f, l);
    CHECK(kp::hash(f) == after);

    // New labels: the game's cells first, then the new ones.
    l[kp::kCircle] = "";
    l[kp::kSquare] = "F";
    p.update(f, l);

    // Each row of the Square cell.
    for (std::uint32_t y = 0; y < 16; ++y) {
        const std::uint32_t a = kBank + (96 + y) * 256 + 72;

        CHECK(std::memcmp(&m[a], &before[a], 24) == 0);
    }

    // The gamepad again: every byte as the game had it.
    p.update(f, kp::Labels{});
    CHECK(!p.painted());
    CHECK(m == before);
}

// Checks that fonts the game loads again are painted again and put back as loaded.
void game_reloads() {
    std::vector<std::uint8_t> m = game_memory(3, 64);
    kp::Fonts f;

    CHECK(kp::find_fonts(m.data(), kRam, kBankWord, kTable, f));
    kp::Labels l{};

    l[kp::kCross] = "W";
    kp::Painter p;

    p.update(f, l);

    // A level loads the fonts anew: they are the game's, painted again, and put back as loaded.
    const std::vector<std::uint8_t> reloaded = game_memory(3, 48);

    m = reloaded;
    p.update(f, l);
    CHECK(p.painted());
    CHECK(m != reloaded);
    p.update(f, kp::Labels{});
    CHECK(m == reloaded);

    // Forgotten (the level is gone): nothing is put back.
    p.update(f, l);
    p.forget();
    const std::vector<std::uint8_t> painted = m;

    p.update(f, kp::Labels{});
    CHECK(m == painted);
}

// Checks that fonts whose tabs are not the game's are left unpainted.
void no_tabs() {
    // Fonts whose shoulder tabs are not the game's: nothing is painted.
    std::vector<std::uint8_t> m = game_memory(3, 64, false);
    const std::vector<std::uint8_t> before = m;
    kp::Fonts f;

    CHECK(kp::find_fonts(m.data(), kRam, kBankWord, kTable, f));
    kp::Labels l{};

    l[kp::kCross] = "KeyW";
    CHECK(!kp::paint(f, l));
    kp::Painter p;

    p.update(f, l);
    CHECK(!p.painted());
    CHECK(m == before);
}

// The value of font 0's texel (u, v) of the icons' row.
std::uint8_t at(const std::vector<std::uint8_t>& m, std::uint32_t u, std::uint32_t v) {
    return m[kBank + (96 + v) * 256 + u];
}

// Checks that a label with nothing to draw leaves a blank tab with no white of its letters.
void blank_keys_and_mice() {
    std::vector<std::uint8_t> m = game_memory(3, 64);
    kp::Fonts f;

    CHECK(kp::find_fonts(m.data(), kRam, kBankWord, kTable, f));
    // A label with nothing to draw: the tab with its letters taken out, none of their white left.
    kp::Labels l{};

    l[kp::kCross] = "~";
    l[kp::kSquare] = "MouseLeft";
    l[kp::kTriangle] = "MouseRight";
    l[kp::kLeftStick] = "WASD";
    l[kp::kRightStick] = "Mouse";
    CHECK(kp::paint(f, l));

    // Each row of the Cross cell's face.
    for (std::uint32_t v = 3; v < 14; ++v) {
        // Each texel across the face.
        for (std::uint32_t u = 4; u < 23; ++u) {
            CHECK(at(m, u, v) != 250);
        }
    }

    // The mice: the left button lit on one, the right on the other.
    bool differ = false;

    // Each row of the two mice's cells.
    for (std::uint32_t v = 0; v < 16; ++v) {
        // Each texel across the cells.
        for (std::uint32_t u = 0; u < 24; ++u) {
            differ |= at(m, 24 + u, v) != at(m, 48 + u, v);
        }
    }

    CHECK(differ);
    // The sticks' cells are painted too, the glyph between them left alone.
    const std::vector<std::uint8_t> game = game_memory(3, 64);
    bool sticks = false;

    // Each row of the sticks' cells.
    for (std::uint32_t v = 0; v < 16; ++v) {
        // The glyph between them: the game's.
        for (std::uint32_t u = 192; u < 208; ++u) {
            CHECK(at(m, u, v) == at(game, u, v));
        }

        // The sticks' cells: painted.
        for (std::uint32_t u = 208; u < 256; ++u) {
            sticks |= at(m, u, v) != at(game, u, v);
        }
    }

    CHECK(sticks);
}

// The white texels of font 0's cell `cell` (the letters' white of draw_tabs is 250).
int whites(const std::vector<std::uint8_t>& m, std::uint32_t u) {
    int n = 0;

    // Each row of the cell.
    for (std::uint32_t v = 0; v < 16; ++v) {
        // Each texel across the cell.
        for (std::uint32_t x = 0; x < 24; ++x) {
            n += at(m, u + x, v) == 250 ? 1 : 0;
        }
    }

    return n;
}

// Font 0's cell at `u` (24 x 16).
std::vector<std::uint8_t> cell_at(const std::vector<std::uint8_t>& m, std::uint32_t u) {
    std::vector<std::uint8_t> cell;

    // Each row of the cell, 24 texels each.
    for (std::uint32_t v = 0; v < 16; ++v) {
        cell.insert(
            cell.end(), &m[kBank + (96 + v) * 256 + u], &m[kBank + (96 + v) * 256 + u + 24]
        );
    }

    return cell;
}

// Paints each character of `label` (the key `name`'s) alone on the key `at`, whose cell starts at
// texel `u`, and checks that each one draws.
void check_each_letter_has_a_glyph(
    kp::Cell at, std::uint32_t u, const std::string& name, const std::string& label
) {
    // Each character of the label alone.
    for (const char c : label) {
        // The line break is not a glyph.
        if (c == '\n') {
            continue;
        }

        std::vector<std::uint8_t> m = game_memory(3, 64);
        kp::Fonts f;

        CHECK(kp::find_fonts(m.data(), kRam, kBankWord, kTable, f));
        kp::Labels one{};

        one[at] = std::string(1, c);
        CHECK(kp::paint(f, one));

        // A character with no glyph is named.
        if (whites(m, u) == 0) {
            std::fprintf(stderr, "no glyph for '%c' (%s)\n", c, name.c_str());
        }

        CHECK(whites(m, u) > 0);
    }
}

// Every key and mouse button a bind can name shows on a key, a tab (L1, lines of at most 5) and a
// narrow key (Cross, lines of at most 4): each of its letters and signs has a glyph, and no two keys
// look alike unless they read the same (left and right Shift).
void every_key_on(kp::Cell at, std::size_t most) {
    const bool narrow = at == kp::kCross;
    const std::uint32_t u = narrow ? 0u : 96u;
    std::set<std::vector<std::uint8_t>> pictures;
    std::set<std::string> texts;

    // Each key and mouse button a bind can name.
    for (int i = 0; i < OPENRAC_BIND_NAME_COUNT; ++i) {
        const std::string name = openrac_bind_names[i].name;

        const std::string label =
            narrow ? openrac::keys::narrow_icon_label(name) : openrac::keys::icon_label(name);
        const std::size_t split = label.find('\n');

        CHECK(label.find('\n', split == std::string::npos ? 0 : split + 1) == std::string::npos);
        CHECK(
            split == std::string::npos ? label.size() <= most
                                       : split <= most && label.size() - split - 1 <= most
        );

        check_each_letter_has_a_glyph(at, u, name, label);
        std::vector<std::uint8_t> m = game_memory(3, 64);
        kp::Fonts f;

        CHECK(kp::find_fonts(m.data(), kRam, kBankWord, kTable, f));
        kp::Labels l{};

        l[at] = name;
        CHECK(kp::paint(f, l));
        CHECK(whites(m, u) > 0);
        const bool same_text = !texts.insert(label).second;
        const bool same_picture = !pictures.insert(cell_at(m, u)).second;

        // Two keys that look alike but read differently are named.
        if (same_picture && !same_text) {
            std::fprintf(stderr, "%s looks like another key\n", name.c_str());
        }

        CHECK(!same_picture || same_text);
    }
}

// Checks that every key name fits and draws on a shoulder tab and on a face button.
void every_key() {
    every_key_on(kp::L1, 5);
    every_key_on(kp::kCross, 4);
}

// Checks that a key on a round icon ends sooner and leaves the game's texels after it.
void narrow_keys() {
    // Where the game's icon is round (the face buttons, the sticks) the key ends four texels sooner
    // than a tab, and the texels after it stay the game's: the text after the icon keeps its gap.
    std::vector<std::uint8_t> m = game_memory(3, 64);
    const std::vector<std::uint8_t> game = game_memory(3, 64);
    kp::Fonts f;

    CHECK(kp::find_fonts(m.data(), kRam, kBankWord, kTable, f));
    kp::Labels l{};

    l[kp::kCross] = "KeyE";
    l[kp::kRightStick] = "Mouse";
    l[kp::L1] = "KeyE";
    CHECK(kp::paint(f, l));

    // Each row of the cells.
    for (std::uint32_t v = 0; v < 16; ++v) {
        // The last four columns of the narrow cells.
        for (std::uint32_t x = 20; x < 24; ++x) {
            CHECK(at(m, x, v) == at(game, x, v));
            CHECK(at(m, 232 + x, v) == at(game, 232 + x, v));
        }
    }

    // The same key as a tab and as a narrow key: not the same picture, and the tab's right border
    // (its last columns) is where the narrow key's ends.
    CHECK(cell_at(m, 0) != cell_at(m, 96));

    // Each row: the tab's last column against the narrow key's.
    for (std::uint32_t v = 0; v < 16; ++v) {
        CHECK(at(m, 19, v) == at(m, 96 + 23, v));
    }

    // Long names take a sign there: return, shift, backspace and space, one glyph each.
    for (const char* name : {"Enter", "ShiftLeft", "Backspace", "Space"}) {
        CHECK(openrac::keys::narrow_icon_label(name).size() == 1);
    }

    CHECK(openrac::keys::narrow_icon_label("CapsLock") == "CAPS\nLOCK");
    CHECK(openrac::keys::narrow_icon_label("Pause") == "PAUS");
}

// Font 0 as the renderer converts it: each texel its palette entry's colour (CSM1 order).
std::vector<std::uint8_t> converted(const std::vector<std::uint8_t>& m) {
    std::vector<std::uint8_t> out(std::size_t{kp::kFontBytes} * 4);
    const std::uint32_t clut = kBank + 3 * kp::kFontBytes;

    // Each texel of font 0, its entry's colour in CSM1 order.
    for (std::uint32_t i = 0; i < kp::kFontBytes; ++i) {
        const std::uint32_t t = m[kBank + i];
        const std::uint32_t e = (t & ~0x18u) | ((t & 8u) << 1) | ((t & 0x10u) >> 1);

        std::memcpy(&out[std::size_t{i} * 4], &m[clut + e * 4], 4);
    }

    return out;
}

// The RGBA bytes of pixel (`x`, `y`) of the sharp picture `big`.
const std::uint8_t* sharp_pixel(const openrac::renderer::sharp_cells::Picture& big, int x, int y) {
    return &big.pixels[static_cast<std::size_t>(y * big.width + x) * 4];
}

// Outside the cells, the texture scaled up: a texel's middle keeps its colour and opacity.
void check_outside_the_cells_is_scaled_up(
    const openrac::renderer::sharp_cells::Picture& big, const std::vector<std::uint8_t>& painted
) {
    // Rows outside the cells, every ninth.
    for (int y = 0; y < 128; y += 9) {
        // Every seventh texel across.
        for (int x = 0; x < 256; x += 7) {
            // The cells' row is checked by check_the_w_key_is_sharp.
            if (y >= 96 && y < 112) {
                continue;
            }

            const std::uint8_t* want = &painted[static_cast<std::size_t>(y * 256 + x) * 4];
            const std::uint8_t* got = sharp_pixel(big, x * 6 + 3, y * 6 + 3);

            // Each channel, near the texel's colour.
            for (int k = 0; k < 4; ++k) {
                CHECK(std::abs(int(got[k]) - int(want[k])) <= (int(want[k]) + 64) / 4);
            }
        }
    }
}

// In the W's key: white strokes and the grey edge, sharp (pixels between the two), and the
// opacity is the texture's.
void check_the_w_key_is_sharp(const openrac::renderer::sharp_cells::Picture& big) {
    int white = 0;
    int between = 0;

    // Each sharp row of the W's key.
    for (int y = 96 * 6; y < 112 * 6; ++y) {
        // Each sharp pixel across the key.
        for (int x = 0; x < 24 * 6; ++x) {
            const std::uint8_t* q = sharp_pixel(big, x, y);

            white += q[0] >= 249 ? 1 : 0;
            between += q[0] > 140 && q[0] < 240 ? 1 : 0;
        }
    }

    CHECK(white > 200);
    CHECK(between > 0);
}

// Checks the sharp pictures made of the painted cells against the game's own fonts.
void sharp_pictures() {
    namespace sharp = openrac::renderer::sharp_cells;
    std::vector<std::uint8_t> m = game_memory(3, 64);
    const std::vector<std::uint8_t> game = converted(m);
    kp::Fonts f;

    CHECK(kp::find_fonts(m.data(), kRam, kBankWord, kTable, f));
    sharp::Picture big;

    // The game's own fonts: drawn as they are.
    CHECK(!sharp::picture(256, 128, game.data(), big));

    kp::Labels l{};

    l[kp::kCross] = "KeyW";
    l[kp::R2] = "MouseLeft";
    kp::Painter p;

    p.update(f, l);
    std::vector<std::uint8_t> painted = converted(m);

    CHECK(sharp::picture(256, 128, painted.data(), big));
    CHECK(big.width == 256 * 6 && big.height == 128 * 6);
    CHECK(big.pixels.size() == static_cast<std::size_t>(big.width * big.height * 4));
    check_outside_the_cells_is_scaled_up(big, painted);
    check_the_w_key_is_sharp(big);
    // The page as the game made it (a texture pack finds its font by it), with both keys' cells.
    std::vector<std::uint8_t> unpainted;
    std::vector<sharp::Found> keys;

    CHECK(sharp::unpainted(256, 128, painted.data(), unpainted, keys));
    CHECK(unpainted == game && keys.size() == 2);
    // A texel of a cell not as painted (another mod's, a game reload): not ours.
    std::vector<std::uint8_t> other = painted;

    other[std::size_t{100 * 256 + 10} * 4] ^= 1;
    CHECK(!sharp::picture(256, 128, other.data(), big));
    // Another size: not ours.
    CHECK(!sharp::picture(128, 256, painted.data(), big));
    // Back on the pad: nothing is sharper.
    p.update(f, kp::Labels{});
    CHECK(!sharp::picture(256, 128, painted.data(), big));
    CHECK(!sharp::picture(256, 128, game.data(), big));
}

// The FNV-1a hash a texture pack knows a texture by (texture_pack::image_hash).
std::uint64_t pack_hash(const openrac::renderer::sharp_cells::Picture& p) {
    std::uint64_t h = 1469598103934665603ull;

    const auto mix = [&](std::uint8_t byte) {
        h ^= byte;
        h *= 1099511628211ull;
    };

    // The width, then the height.
    for (const int side : {p.width, p.height}) {
        // Each of the four bytes, low first.
        for (int i = 0; i < 4; ++i) {
            mix(static_cast<std::uint8_t>(static_cast<std::uint32_t>(side) >> (8 * i)));
        }
    }

    // Each byte of the picture.
    for (const std::uint8_t byte : p.pixels) {
        mix(byte);
    }

    return h;
}

// The side of an atlas square, a cell of the game's font.
constexpr int kSquare = 16;

// Returns the cell of `keys` found at texel `x`; the test stops when there is none.
const openrac::renderer::sharp_cells::Found& key_at(
    const std::vector<openrac::renderer::sharp_cells::Found>& keys, int x
) {
    // The painted cell found at x.
    for (const openrac::renderer::sharp_cells::Found& k : keys) {
        // The cell at x is the one.
        if (k.x == x) {
            return k;
        }
    }

    CHECK(false);

    return keys[0];
}

// Returns how many texels of the atlas square at column `col`, row `row` have any opacity.
int square_ink(const openrac::renderer::sharp_cells::Picture& p, int col, int row) {
    int n = 0;

    // Each row of the square.
    for (int y = row * kSquare; y < (row + 1) * kSquare; ++y) {
        // Each texel across the square.
        for (int x = col * kSquare; x < (col + 1) * kSquare; ++x) {
            n += p.pixels[(static_cast<std::size_t>(y * p.width + x) * 4) + 3] != 0 ? 1 : 0;
        }
    }

    return n;
}

// The dump shows the atlas with the keys drawn in: the same size and glyphs, opaque keys.
void check_shown_atlas(
    const openrac::renderer::sharp_cells::Found& w,
    const openrac::renderer::sharp_cells::Picture& atlas
) {
    CHECK(w.shown != nullptr && w.shown.get() != &atlas);
    CHECK(w.shown->width == atlas.width && w.shown->height == atlas.height);
    const auto key_row = static_cast<std::ptrdiff_t>(3 * kSquare * atlas.width * 4);

    CHECK(
        std::equal(atlas.pixels.begin(), atlas.pixels.begin() + key_row, w.shown->pixels.begin())
    );
    const auto shown_alpha = [&](int x, int y) {
        return w.shown->pixels[(static_cast<std::size_t>(y * atlas.width + x) * 4) + 3];
    };

    // The middles of the tab and of the narrow key.
    CHECK(shown_alpha(12, 56) == 0x80 && shown_alpha(36, 56) == 0x80);
}

// The glyph atlas: one picture for every key, the same in every game (its name in a pack is its
// hash, docs/port/TEXTURE_PACKS.md), a texel a font texel, with the port's own glyphs alone.
void test_glyph_atlas_squares() {
    const auto atlas = kp::glyph_atlas();

    CHECK(atlas != nullptr && atlas->width == 14 * kSquare && atlas->height == 4 * kSquare);
    CHECK(pack_hash(*atlas) == 0x3df8f8168d0a7163ull);

    // Three rows of glyphs: the signs, the named keys and arrows, the mice and the wheel's ways.
    for (const auto [row, count] : {std::pair{0, 14}, std::pair{1, 8}, std::pair{2, 9}}) {
        // Each square of the row holds a glyph, up to the row's count.
        for (int col = 0; col < 14; ++col) {
            CHECK((square_ink(*atlas, col, row) > 0) == (col < count));
        }
    }

    // Crisp: every texel is clear, the glyphs' white or their grey edge; the keys' row is clear.
    for (std::size_t i = 0; i < atlas->pixels.size(); i += 4) {
        const std::uint8_t* t = &atlas->pixels[i];
        const bool keys = i / 4 >= static_cast<std::size_t>(3 * kSquare * atlas->width);

        CHECK(t[3] == 0 || (!keys && t[3] == 0x80 && (t[0] == 255 || t[0] == 128)));
    }
}

// Checks what each painted key names for a pack, without letters in the font: its own picture, and
// its letters as they are, which no pack has.
void glyph_atlas() {
    namespace sharp = openrac::renderer::sharp_cells;
    const auto atlas = kp::glyph_atlas();

    std::vector<std::uint8_t> m = game_memory(3, 64);
    kp::Fonts f;

    CHECK(kp::find_fonts(m.data(), kRam, kBankWord, kTable, f));
    kp::Labels l{};

    l[kp::kCross] = "KeyW";
    l[kp::R2] = "MouseLeft";
    kp::Painter p;

    p.update(f, l);
    std::vector<std::uint8_t> painted = converted(m);
    std::vector<std::uint8_t> unpainted;
    std::vector<sharp::Found> keys;

    CHECK(sharp::unpainted(256, 128, painted.data(), unpainted, keys));
    CHECK(keys.size() == 2);
    // Cross, a narrow key: its picture, a texel a font texel, then its letters.
    const sharp::Found& w = key_at(keys, 0);

    CHECK(w.atlas == atlas && w.font == nullptr && w.glyphs.size() == 2);
    CHECK(w.blank.size() == w.sharp.size() && w.blank != w.sharp);
    CHECK(w.glyphs[0].ax == 24 && w.glyphs[0].ay == 48 && w.glyphs[0].aw == 24);
    CHECK(w.glyphs[0].w == 24.0f && w.glyphs[0].h == 16.0f);
    // The key's own picture replaces the game's key when a pack draws one; the letters do not.
    CHECK(w.glyphs[0].replaces && !w.glyphs[1].replaces && w.glyphs[1].inked);
    CHECK(key_at(keys, 168).glyphs[0].ax == 0);
    check_shown_atlas(w, *atlas);

    // With a pack that leaves everything out, the letters are still there.
    std::vector<std::uint8_t> out(w.blank.size() / 3 * 4, 0x80);

    // The blank key's colours.
    for (std::size_t i = 0; i < w.blank.size() / 3; ++i) {
        std::copy_n(&w.blank[i * 3], 3, &out[i * 4]);
    }

    sharp::draw_glyphs(w, {}, 24 * w.scale, 16 * w.scale, out.data());

    // Every texel is the sharper picture's.
    for (std::size_t i = 0; i < w.sharp.size() / 3; ++i) {
        CHECK(std::equal(&out[i * 4], &out[i * 4] + 3, &w.sharp[i * 3]));
    }

    p.update(f, kp::Labels{});
}

// The letters' white and grey edge are opaque entries of the tab: a clear grey around the tab (as
// the game's fonts have) never leaves a hole in a key.
void edge_is_opaque() {
    std::vector<std::uint8_t> m = game_memory(3, 64);
    std::uint8_t* palette = m.data() + kBank + std::size_t{3} * kp::kFontBytes;

    // Entry 128 is the middle grey: clear, and in the L1 tab's top row, outside the face.
    palette[128 * 4 + 3] = 0;
    std::uint8_t* font = m.data() + kBank;
    const std::uint32_t l1 = 96 * 256 + 96;

    font[l1 + 4] = 128;
    std::vector<std::uint8_t> before(
        font + std::ptrdiff_t{96} * 256, font + std::ptrdiff_t{112} * 256
    );
    kp::Fonts f;

    CHECK(kp::find_fonts(m.data(), kRam, kBankWord, kTable, f));
    kp::Labels l{};

    l[kp::L1] = "W";
    CHECK(kp::paint(f, l));
    const auto opaque = [&](std::uint8_t i) {
        // The palette's CSM1 order leaves entry 128 where it is.
        return palette[i * 4 + 3] == 0x80;
    };

    // Each row of the cell.
    for (int y = 0; y < 16; ++y) {
        // Each texel across the cell.
        for (int x = 0; x < 24; ++x) {
            const std::size_t at =
                (static_cast<std::size_t>(y) * 256) + 96 + static_cast<std::size_t>(x);

            // Only where the game's tab was opaque: its clear texels may stay clear.
            if (opaque(before[at])) {
                CHECK(opaque(font[(std::size_t{96} * 256) + at]));
            }
        }
    }
}

// Checks that labels too long for a key, or with unknown letters, still paint.
void long_labels() {
    // A label longer than a key holds, or with letters the font has not: drawn as far as it fits.
    std::vector<std::uint8_t> m = game_memory(3, 64);
    kp::Fonts f;

    CHECK(kp::find_fonts(m.data(), kRam, kBankWord, kTable, f));
    kp::Labels l{};

    l[kp::R2] = "ABCDEFGHIJ";
    l[kp::L1] = "[;]";
    CHECK(kp::paint(f, l));
}

// A font laid out as the game's: each capital and digit a hollow box, capitals rows 3 to 12 of
// their 16 x 16 cells, and Q with a tail down to row 14.
void draw_letters(std::uint8_t* font) {
    std::memset(font, 0, std::size_t{80} * 256);
    const auto box = [&](int u, int v, int bottom) {
        // Each row of the box.
        for (int y = 3; y <= bottom; ++y) {
            // Each texel across the box: its rim or its hole.
            for (int x = 1; x <= 9; ++x) {
                const bool rim = x <= 2 || x >= 8 || y <= 4 || y >= 11;

                font[(v + y) * 256 + u + x] = rim ? 200 : 0;
            }
        }
    };

    // Each capital's box.
    for (int g = 0; g < 26; ++g) {
        box((g % 13) * 16, (g / 13) * 16, g == 'Q' - 'A' ? 14 : 12);
    }

    // Each digit's box.
    for (int d = 0; d < 10; ++d) {
        box(d * 16, 64, 12);
    }
}

// Clears the row of cells most of the font's signs are in: a font without them.
void clear_signs(std::uint8_t* font) {
    std::memset(font + std::size_t{80} * 256, 0, std::size_t{16} * 256);
}

// Returns the first and last rows of font 1's cell at texel `u` with a white texel; (16, -1) when
// none has one.
std::pair<int, int> white_rows(const kp::Fonts& f, std::uint32_t u) {
    int top = 16;
    int bottom = -1;
    // The tabs' letters are entry 250, the brightest: the keys' white (key_prompts_fonts.h).
    constexpr std::uint8_t kWhite = 250;

    // Each row of the cell.
    for (int y = 0; y < 16; ++y) {
        // Each texel across the cell.
        for (int x = 0; x < 24; ++x) {
            // A white texel widens the rows.
            if (f.font[1][(96 + y) * 256 + u + x] == kWhite) {
                top = std::min(top, y);
                bottom = std::max(bottom, y);
            }
        }
    }

    return std::pair{top, bottom};
}

// With a font of the game's layout, capitals and digits come from it: as tall as the 5 x 7
// letters (rows 5 to 11), a tail below them kept on the face, and the dump's atlas leaves them out.
void game_letters() {
    namespace sharp = openrac::renderer::sharp_cells;
    std::vector<std::uint8_t> m = game_memory(3, 64);

    draw_letters(m.data() + kBank + kp::kFontBytes);
    clear_signs(m.data() + kBank + kp::kFontBytes);
    kp::Fonts f;

    CHECK(kp::find_fonts(m.data(), kRam, kBankWord, kTable, f));
    kp::Labels l{};

    l[kp::L1] = "KeyE";
    l[kp::R1] = "KeyQ";
    l[kp::L2] = "Minus";
    CHECK(kp::paint(f, l));
    // The rows E made white in the second font's L1 cell, and Q's in R1.
    CHECK(white_rows(f, 96) == std::pair(5, 11));
    const auto [q_top, q_bottom] = white_rows(f, 144);
    CHECK(q_top == 5 && q_bottom > 11 && q_bottom < 14);
    // The keys' parts: E's square laid over a box as large as the letters' scale makes it.
    const std::vector<std::uint8_t> painted = converted(m);
    std::vector<std::uint8_t> unpainted;
    std::vector<sharp::Found> keys;

    CHECK(sharp::unpainted(256, 128, painted.data(), unpainted, keys));

    // Each painted cell.
    for (const sharp::Found& k : keys) {
        // E on L1: the font's fifth glyph, its whole 16 x 16 cell drawn 4 sharp pixels a glyph
        // texel (16 * 4 / 6 key texels), its capitals' middle (row 8) on row 8.5.
        if (k.x == 96) {
            CHECK(k.glyphs.size() == 2 && k.glyphs[1].font == 4 && k.glyphs[1].aw == 0);
            CHECK(k.font != nullptr && k.font->glyphs[4].fx == 64 && k.font->glyphs[4].fy == 0);
            CHECK(
                std::fabs(k.glyphs[1].w - 64.0f / 6.0f) < 0.01f
                && std::fabs(k.glyphs[1].y - 19.0f / 6.0f) < 0.01f
            );
        }

        // The minus sign, which this font has not, is the port's own glyph: its square is the
        // atlas's first, as many texels as the font's cell.
        if (k.x == 120) {
            CHECK(k.glyphs.size() == 2 && k.glyphs[1].font < 0 && k.glyphs[1].ax == 0);
            CHECK(k.glyphs[1].ay == 0 && k.glyphs[1].aw == kSquare && k.glyphs[1].ah == kSquare);
        }
    }
}

// The label cells the pack tests paint: E and '-' of the font on L1 and L2, the port's own mouse on
// R1 and '[' on R2.
kp::Labels pack_labels() {
    kp::Labels l{};

    l[kp::L1] = "KeyE";
    l[kp::L2] = "Minus";
    l[kp::R1] = "MouseLeft";
    l[kp::R2] = "BracketLeft";

    return l;
}

// The painted cells of the first font with the game's letters and a '-' in the second one, ordered
// by place.
std::vector<openrac::renderer::sharp_cells::Found> pack_cells(
    const kp::Labels& labels = pack_labels()
) {
    std::vector<std::uint8_t> m = game_memory(3, 64);
    std::uint8_t* font = m.data() + kBank + kp::kFontBytes;

    draw_letters(font);
    clear_signs(font);

    // The font's '-': two rows at the 6th column and row of its cells.
    for (int y = 88; y < 90; ++y) {
        // Its eight texels.
        for (int x = 82; x < 90; ++x) {
            font[y * 256 + x] = 200;
        }
    }

    kp::Fonts f;

    CHECK(kp::find_fonts(m.data(), kRam, kBankWord, kTable, f));
    CHECK(kp::paint(f, labels));
    std::vector<std::uint8_t> game;
    std::vector<openrac::renderer::sharp_cells::Found> cells;

    CHECK(openrac::renderer::sharp_cells::unpainted(256, 128, converted(m).data(), game, cells));
    openrac::renderer::sharp_cells::set({});
    // The fonts' tabs are the same here, so each font's page matches: the first one's cells.
    CHECK(cells.size() >= 4);
    cells.resize(4);

    return cells;
}

// The cell `c` drawn with a pack's pictures `pack` over its blank key: RGB, as its sharper picture.
std::vector<std::uint8_t> with_pack(
    const openrac::renderer::sharp_cells::Found& c,
    const openrac::renderer::sharp_cells::PackPictures& pack
) {
    const std::size_t texels = c.blank.size() / 3;
    std::vector<std::uint8_t> rgba(texels * 4, 0x80);
    std::vector<std::uint8_t> out;

    // The blank key's colours.
    for (std::size_t i = 0; i < texels; ++i) {
        std::copy_n(&c.blank[i * 3], 3, &rgba[i * 4]);
    }

    openrac::renderer::sharp_cells::draw_glyphs(c, pack, c.w * c.scale, c.h * c.scale, rgba.data());

    // The colours alone.
    for (std::size_t i = 0; i < texels; ++i) {
        out.insert(out.end(), &rgba[i * 4], &rgba[i * 4] + 3);
    }

    return out;
}

// Returns the largest difference of a channel between two pictures of one size.
int apart(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b) {
    int most = a.size() == b.size() ? 0 : 256;

    // Each channel of each texel.
    for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
        most = std::max(most, std::abs(a[i] - b[i]));
    }

    return most;
}

// The dump's atlas holds none of the font's glyphs, and one left as dumped, or all clear, draws
// every key as it is without a pack.
void test_a_dump_changes_nothing() {
    namespace sharp = openrac::renderer::sharp_cells;
    const auto cells = pack_cells();
    const sharp::Picture& shown = *cells.front().shown;

    // The font's '-' is not in the atlas; the '=' made of two of it neither; '[' and the mouse are.
    CHECK(square_ink(shown, 0, 0) == 0 && square_ink(shown, 1, 0) == 0);
    CHECK(square_ink(shown, 2, 0) > 0 && square_ink(shown, 1, 2) > 0);
    sharp::Picture clear = shown;

    std::fill(clear.pixels.begin(), clear.pixels.end(), std::uint8_t{0});

    // Each key, from the two packs.
    for (const sharp::Found& c : cells) {
        // One step of rounding apart at most.
        CHECK(apart(with_pack(c, {&shown}), c.sharp) <= 1);
        CHECK(apart(with_pack(c, {&clear}), c.sharp) <= 1);
    }
}

// Backspace's cross stays open and has a soft edge, as the grey one is as bright as the glyph in the
// first two games; a pack with the square as older dumps show it gets the new one too.
void test_backspace_shows_its_cross() {
    namespace sharp = openrac::renderer::sharp_cells;
    kp::Labels labels = pack_labels();

    labels[kp::kCross] = "Backspace";
    const auto cells = pack_cells(labels);
    const sharp::Found& key = key_at(cells, 0);
    sharp::Picture packed = *key.shown;
    int crossed = 0;

    // Each row of backspace's square: the third of the second row.
    for (int y = kSquare; y < 2 * kSquare; ++y) {
        int gap = 0;
        bool ink = false;

        // Across the square: the clear texels between two of ink.
        for (int x = 2 * kSquare; x < 3 * kSquare; ++x) {
            const std::size_t at = static_cast<std::size_t>(y * packed.width + x) * 4;

            // Ink ends a gap, which is two texels wide at least.
            if (packed.pixels[at + 3] != 0) {
                CHECK(!ink || gap != 1);
                crossed += ink && gap > 1 ? 1 : 0;
                ink = true;
                gap = 0;
            } else {
                ++gap;
            }

            // The square as older dumps show it, for the pack below.
            std::copy_n(&key.atlas->pixels[at], 4, &packed.pixels[at]);
        }
    }

    // Two arms, one middle: a gap or two on each of the cross's five rows.
    CHECK(crossed == 7);
    CHECK(packed.pixels != key.shown->pixels);
    CHECK(apart(with_pack(key, {&packed}), key.sharp) <= 1);
    // Its edge is a quarter of the way from the face's grey, the middle of the blank key, to white.
    const std::size_t rows = key.blank.size() / 3 / static_cast<std::size_t>(key.w * key.scale);
    const std::size_t middle = (rows + 1) * static_cast<std::size_t>(key.w * key.scale) / 2;
    const int face = key.blank[middle * 3];

    CHECK(std::abs(key.edge[0] - (face + (key.white[0] - face) / 4)) <= 1);
}

// A pack's picture of the game's font draws the keys' letters and its signs, in its colours; the
// port's own glyphs stay.
void test_a_pack_font_reaches_the_keys() {
    namespace sharp = openrac::renderer::sharp_cells;
    const auto cells = pack_cells();
    const sharp::GlyphFont& game = *cells.front().font;
    sharp::Picture font{game.width, game.height, game.rgba};

    // The edit: no red, and E's and '-''s cells filled (their first texel's row to its last).
    for (int y = 0; y < font.height; ++y) {
        // Across the font.
        for (int x = 0; x < font.width; ++x) {
            std::uint8_t* t = &font.pixels[static_cast<std::size_t>(y * font.width + x) * 4];
            const bool e = x >= 66 && x < 74 && y >= 3 && y < 13;
            const bool minus = x >= 82 && x < 90 && y >= 86 && y < 92;

            // A filled texel is as bright as the font's letters (entry 200), green and blue.
            if (e || minus) {
                t[1] = t[2] = 200;
                t[3] = 0x80;
            }

            t[0] = 0;
        }
    }

    const auto key = [&](int x) {
        const sharp::Found& c = key_at(cells, x);

        return std::pair{with_pack(c, {.font = &font}), c.sharp};
    };
    // The middle of the keys' faces: E's and '-''s cells are filled there now.
    const std::size_t middle = (static_cast<std::size_t>(50 * 144) + 80) * 3;

    // E on L1 and '-' on L2: the fill, without red.
    for (const int x : {96, 120}) {
        const auto [drawn, sharp] = key(x);

        CHECK(apart(drawn, sharp) > 100);
        CHECK(drawn[middle] < 10 && drawn[middle + 1] > 220 && drawn[middle + 2] > 220);
    }

    // The mouse on R1 and '[' on R2 are not the font's.
    CHECK(apart(key(144).first, key(144).second) <= 1);
    CHECK(apart(key(168).first, key(168).second) <= 1);
}

// A pack's picture of the older atlas (672 x 352, squares of 48) still draws every glyph it has,
// the letters too, where the pack has none of the atlas now.
void test_an_older_atlas_still_draws() {
    namespace sharp = openrac::renderer::sharp_cells;
    const auto cells = pack_cells();
    const sharp::OldAtlas& old = cells.front().old;

    CHECK(old.name == 0x727338c69845d62eull && old.width == 672 && old.height == 352);
    sharp::Picture packed{old.width, old.height, {}};

    packed.pixels.assign(static_cast<std::size_t>(old.width * old.height) * 4, 0);
    // Fills the box at (x, y), `w` x `h`, with an opaque red.
    const auto fill = [&](int left, int top, int w, int h) {
        // Each row of the box.
        for (int y = top; y < top + h; ++y) {
            // Across the row.
            for (int x = left; x < left + w; ++x) {
                std::uint8_t* t = &packed.pixels[static_cast<std::size_t>(y * old.width + x) * 4];

                t[0] = 250;
                t[3] = 0x80;
            }
        }
    };

    // E's square and the mouse's with its left button lit; the rest clear.
    fill(4 * 48, 0, 48, 48);
    fill(48, 5 * 48, 48, 48);
    const std::size_t middle = (static_cast<std::size_t>(50 * 144) + 80) * 3;

    // E on L1 and the mouse on R1 are red now; the other two as without a pack.
    for (const sharp::Found& c : cells) {
        const auto drawn = with_pack(c, {.old = &packed});

        // The two the pack draws.
        if (c.x == 96 || c.x == 144) {
            CHECK(drawn[middle] == 250 && drawn[middle + 1] == 0);
        } else {
            CHECK(apart(drawn, c.sharp) <= 1);
        }
    }

    // The atlas now comes first: the older one is not read beside it.
    const sharp::Found& e = key_at(cells, 96);

    CHECK(apart(with_pack(e, {e.shown.get(), &packed}), e.sharp) <= 1);

    // The older wide key's picture takes the tab's place.
    fill(0, 288, 96, 64);
    CHECK(with_pack(key_at(cells, 168), {.old = &packed})[0] == 250);
}

// Returns the keys glyphs_centred() paints: the letters, the digits, then signs, mice, long names.
std::vector<std::string> centred_keys() {
    std::vector<std::string> out;

    // The letter keys.
    for (char c = 'A'; c <= 'Z'; ++c) {
        out.push_back(std::string("Key") + c);
    }

    // The digit keys.
    for (char c = '0'; c <= '9'; ++c) {
        out.push_back(std::string("Digit") + c);
    }

    // Signs, mice and long names.
    for (const char* k :
         {"Minus",
          "Equal",
          "BracketLeft",
          "Slash",
          "Period",
          "Enter",
          "ShiftLeft",
          "Backspace",
          "ArrowUp",
          "ArrowLeft",
          "Mouse",
          "MouseLeft",
          "WheelUp",
          "MouseBack",
          "Space",
          "Tab",
          "Escape",
          "End"}) {
        out.emplace_back(k);
    }

    return out;
}

// The box around a cell's white pixels in a sharp picture, in sharp pixels from the cell's corner.
struct WhiteBox {
    int left = 144;   // The first column with white; 144 when none has.
    int right = -1;   // One past the last column with white.
    int top = 96;     // The first row with white; 96 when none has.
    int bottom = -1;  // One past the last row with white.
};

// Returns the box around the letters' white in the icons' row cell at texel `u` of `big`.
WhiteBox white_box(const openrac::renderer::sharp_cells::Picture& big, int u) {
    WhiteBox box;

    // Each sharp row of the cell.
    for (int y = 0; y < 96; ++y) {
        // Each sharp pixel across the cell.
        for (int x = 0; x < 144; ++x) {
            const std::uint8_t* px =
                &big.pixels[static_cast<std::size_t>((96 * 6 + y) * big.width + u * 6 + x) * 4];

            // The letters' white, not the face's grey nor their grey edge.
            if (px[3] >= 0x80 && std::min({px[0], px[1], px[2]}) > 160) {
                box.left = std::min(box.left, x);
                box.right = std::max(box.right, x + 1);
                box.top = std::min(box.top, y);
                box.bottom = std::max(box.bottom, y + 1);
            }
        }
    }

    return box;
}

// Every key's glyphs alone on a tab and on a narrow key, in the sharp picture: the white centred on
// the face across (one sharp pixel off at most), and every capital and digit on the same rows.
void glyphs_centred() {
    namespace sharp = openrac::renderer::sharp_cells;

    const std::vector<std::string> keys = centred_keys();
    // The faces' middles across in sharp pixels: a tab's texels 4 to 22, a narrow key's 4 to 18.
    constexpr int kTabMiddle = (4 + 23) * 3;
    constexpr int kNarrowMiddle = (4 + 19) * 3;
    int cap_top = -1;
    int cap_bottom = -1;

    // Each key on a tab and on a narrow key.
    for (const std::string& key : keys) {
        std::vector<std::uint8_t> m = game_memory(3, 64);

        draw_letters(m.data() + kBank + kp::kFontBytes);
        kp::Fonts f;

        CHECK(kp::find_fonts(m.data(), kRam, kBankWord, kTable, f));
        kp::Labels l{};

        l[kp::L1] = key;
        l[kp::kCross] = key;
        CHECK(kp::paint(f, l));
        sharp::Picture big;

        CHECK(sharp::picture(256, 128, converted(m).data(), big));

        // The tab, then the narrow key.
        for (const auto [u, middle] : {std::pair{96, kTabMiddle}, std::pair{0, kNarrowMiddle}}) {
            const WhiteBox box = white_box(big, u);

            CHECK(box.right > box.left);
            CHECK(std::abs(box.left + box.right - 2 * middle) <= 2);

            // Capitals and digits (Q's tail aside): one top and one foot.
            if ((key.size() == 4 && key != "KeyQ") || key.starts_with("Digit")) {
                cap_top = cap_top < 0 ? box.top : cap_top;
                cap_bottom = cap_bottom < 0 ? box.bottom : cap_bottom;
                CHECK(box.top == cap_top && box.bottom == cap_bottom);
                // Their middle on the game's tab text's middle row (8.5).
                CHECK(std::abs(box.top + box.bottom - 2 * 51) <= 1);
            }
        }
    }
}

// F1 to F12 are one size on a tab, and one on a narrow key, where F10 is the widest.
void test_function_keys_are_one_size() {
    namespace sharp = openrac::renderer::sharp_cells;
    std::array<int, 2> top = {-1, -1};
    std::array<int, 2> bottom = {-1, -1};

    // Each function key on a tab and on a narrow key.
    for (int n = 1; n <= 12; ++n) {
        std::vector<std::uint8_t> m = game_memory(3, 64);

        draw_letters(m.data() + kBank + kp::kFontBytes);
        kp::Fonts f;

        CHECK(kp::find_fonts(m.data(), kRam, kBankWord, kTable, f));
        kp::Labels l{};

        l[kp::L1] = l[kp::kCross] = "F" + std::to_string(n);
        CHECK(kp::paint(f, l));
        sharp::Picture big;

        CHECK(sharp::picture(256, 128, converted(m).data(), big));

        // The narrow key's cell, then the tab's.
        for (const std::size_t i : {0u, 1u}) {
            const WhiteBox box = white_box(big, i == 0 ? 0 : 96);

            top[i] = n == 1 ? box.top : top[i];
            bottom[i] = n == 1 ? box.bottom : bottom[i];
            CHECK(box.bottom > box.top && box.top == top[i] && box.bottom == bottom[i]);
        }
    }
}

// Characterisation (pinned before the refactor that splits key_picture, place, draw_bits,
// blank_key, sharp_picture, glyph_font, read_font, add_font_signs, add_own_glyphs and paint):
// the hashes below are today's output, copied from a run, so a split that moves one texel fails.

// A running FNV-1a over bytes, 64 bits (the offset basis and prime of FNV-1a 64).
struct Fnv {
    // The hash so far, starting at FNV-1a 64's offset basis.
    std::uint64_t h = 1469598103934665603ull;

    // Mixes the bytes [p, p + n) in.
    void bytes(const void* p, std::size_t n) {
        const auto* b = static_cast<const std::uint8_t*>(p);

        // Each byte is xored in, then multiplied by the FNV prime.
        for (std::size_t i = 0; i < n; ++i) {
            h ^= b[i];
            h *= 1099511628211ull;
        }
    }

    // Mixes a value's bytes in.
    template <class T>
    void value(const T& v) {
        bytes(&v, sizeof(v));
    }

    // Mixes a vector's bytes in, its size first.
    void vec(const std::vector<std::uint8_t>& v) {
        value(v.size());
        bytes(v.data(), v.size());
    }
};

// What paint() made of one case, each part hashed apart so a failure names the part.
struct Painted {
    std::uint64_t rows = 0;    // the fonts' texels in game memory
    std::uint64_t sharp = 0;   // every painted cell's sharp picture
    std::uint64_t blank = 0;   // every painted cell's picture without its glyphs
    std::uint64_t glyphs = 0;  // every painted cell's glyph parts
    std::uint64_t shown = 0;   // the atlas as a dump shows it
    std::uint64_t font = 0;    // the game font the keys take glyphs from (0: none)
};

// Font `i` of `m` as the renderer converts it: each texel its palette entry's colour (CSM1 order).
std::vector<std::uint8_t> converted_font(const std::vector<std::uint8_t>& m, std::uint32_t i) {
    std::vector<std::uint8_t> out(std::size_t{kp::kFontBytes} * 4);
    const std::uint32_t clut = kBank + 3 * kp::kFontBytes;

    // Each texel's entry with bits 3 and 4 swapped (CSM1), then its 4 bytes.
    for (std::uint32_t t = 0; t < kp::kFontBytes; ++t) {
        const std::uint32_t v = m[kBank + i * kp::kFontBytes + t];
        const std::uint32_t e = (v & ~0x18u) | ((v & 8u) << 1) | ((v & 0x10u) >> 1);

        std::memcpy(&out[static_cast<std::size_t>(t) * 4], &m[clut + e * 4], 4);
    }

    return out;
}

// Mixes each of `cells` into the hashes: its place and sharp picture into `sharp_h`, its blank
// picture into `blank_h`, and its glyph parts into `glyphs_h`.
void hash_cells(
    const std::vector<openrac::renderer::sharp_cells::Found>& cells,
    Fnv& sharp_h,
    Fnv& blank_h,
    Fnv& glyphs_h
) {
    // Each cell's pictures and glyph parts.
    for (const openrac::renderer::sharp_cells::Found& c : cells) {
        sharp_h.value(c.x);
        sharp_h.value(c.scale);
        sharp_h.vec(c.sharp);
        blank_h.vec(c.blank);
        glyphs_h.value(c.glyphs.size());

        // Each part: its squares, its glyph of the font and its place in the cell.
        for (const openrac::renderer::sharp_cells::Glyph& g : c.glyphs) {
            glyphs_h.value(std::array{g.ax, g.ay, g.aw, g.ah});
            glyphs_h.value(std::array{g.x, g.y, g.w, g.h});
            glyphs_h.value(std::array{g.old.x, g.old.y, g.old.w, g.old.h});
            glyphs_h.value(g.font);
            glyphs_h.value(g.replaces);
            glyphs_h.value(g.inked);
        }
    }
}

// Mixes the game font `gf` the keys take glyphs from into `font_h`: its size, its texels and
// each glyph.
void hash_glyph_font(const openrac::renderer::sharp_cells::GlyphFont& gf, Fnv& font_h) {
    font_h.value(gf.width);
    font_h.value(gf.height);
    font_h.vec(gf.rgba);

    // Each glyph's cell and copies.
    for (const openrac::renderer::sharp_cells::FontGlyph& g : gf.glyphs) {
        font_h.value(std::array{g.fx, g.fy, g.fw, g.fh});
        font_h.value(std::array{g.first, g.second});
        font_h.value(g.mirror);
    }
}

// Mixes the first font's dump of the atlas into `shown_h`, and its game font, when it has one,
// into `font_h`, kept in `out.font`.
void hash_first_font(
    const std::vector<openrac::renderer::sharp_cells::Found>& cells,
    Fnv& shown_h,
    Fnv& font_h,
    Painted& out
) {
    CHECK(!cells.empty() && cells[0].shown != nullptr);
    shown_h.value(cells[0].shown->width);
    shown_h.value(cells[0].shown->height);
    shown_h.vec(cells[0].shown->pixels);

    // No game font: its hash stays 0.
    if (cells[0].font != nullptr) {
        hash_glyph_font(*cells[0].font, font_h);
        out.font = font_h.h;
    }
}

// Paints `l` over `fonts` fonts made here (font 1 with the game's letters when `letters`), and
// hashes what came out of it.
Painted painted_case(int fonts, int used, bool letters, const kp::Labels& l) {
    namespace sharp = openrac::renderer::sharp_cells;
    std::vector<std::uint8_t> m = game_memory(fonts, used);

    // The game's layout of capitals and digits in the second font, when asked.
    if (letters) {
        draw_letters(m.data() + kBank + kp::kFontBytes);
    }

    kp::Fonts f;

    CHECK(kp::find_fonts(m.data(), kRam, kBankWord, kTable, f));
    CHECK(kp::paint(f, l));
    Painted out;
    Fnv rows;

    rows.bytes(m.data() + kBank, static_cast<std::size_t>(fonts) * kp::kFontBytes);
    out.rows = rows.h;
    Fnv sharp_h;
    Fnv blank_h;
    Fnv glyphs_h;
    Fnv shown_h;
    Fnv font_h;

    // Each font's page: its painted cells, ordered by place.
    for (int i = 0; i < fonts; ++i) {
        std::vector<std::uint8_t> game;
        std::vector<sharp::Found> cells;

        CHECK(
            sharp::unpainted(
                256, 128, converted_font(m, static_cast<std::uint32_t>(i)).data(), game, cells
            )
        );
        std::sort(cells.begin(), cells.end(), [](const sharp::Found& a, const sharp::Found& b) {
            return a.x < b.x;
        });

        hash_cells(cells, sharp_h, blank_h, glyphs_h);

        // The first font's dump of the atlas and its game font.
        if (i == 0) {
            hash_first_font(cells, shown_h, font_h, out);
        }
    }

    out.sharp = sharp_h.h;
    out.blank = blank_h.h;
    out.glyphs = glyphs_h.h;
    out.shown = shown_h.h;
    // The renderer's pages are left as the next test expects: none.
    openrac::renderer::sharp_cells::set({});

    return out;
}

// Returns whether `got` is `want`, printing both when not (the value to pin is then on stderr).
bool pinned(const char* what, std::uint64_t got, std::uint64_t want) {
    // A changed value names itself.
    if (got != want) {
        std::fprintf(
            stderr,
            "%s: 0x%016llxull, pinned 0x%016llxull\n",
            what,
            static_cast<unsigned long long>(got),
            static_cast<unsigned long long>(want)
        );
    }

    return got == want;
}

// Every kind of label on the ten cells, with the port's own 5 x 7 letters (no game layout): words,
// a two-line label, signs, mice, the wheel, a label too long to fit and a sign with no glyph.
kp::Labels own_letter_labels() {
    kp::Labels l{};

    l[kp::kCross] = "KeyW";
    l[kp::kSquare] = "MouseLeft";
    l[kp::kTriangle] = "WheelUp";
    l[kp::kCircle] = "Numpad4";
    l[kp::L1] = "Space";
    l[kp::L2] = "Minus";
    l[kp::R1] = "ABCDEFGHIJ";
    l[kp::R2] = "MouseRight";
    l[kp::kLeftStick] = "WASD";
    l[kp::kRightStick] = "Mouse";

    return l;
}

// The same with labels whose capitals, digits and signs come from a font of the game's layout.
kp::Labels game_letter_labels() {
    kp::Labels l{};

    l[kp::kCross] = "KeyQ";
    l[kp::kSquare] = "Digit7";
    l[kp::kTriangle] = "~";
    l[kp::kCircle] = "Enter";
    l[kp::L1] = "KeyE";
    l[kp::L2] = "Slash";
    l[kp::R1] = "CapsLock";
    l[kp::R2] = "MouseMiddle";
    l[kp::kLeftStick] = "ArrowUp";
    l[kp::kRightStick] = "MouseBack";

    return l;
}

// The fonts' texels paint() writes into game memory, for three fonts, two fonts and the game's
// letters (pinned as found).
void test_painted_texels_are_pinned() {
    // 64 and 40: how many palette entries the made fonts' texels use (game_memory).
    CHECK(pinned(
        "rows own", painted_case(3, 64, false, own_letter_labels()).rows, 0x148580eafd9415b0ull
    ));
    CHECK(pinned(
        "rows two", painted_case(2, 40, false, own_letter_labels()).rows, 0x67d5dd8369794823ull
    ));
    CHECK(pinned(
        "rows game", painted_case(3, 64, true, game_letter_labels()).rows, 0xbc32fed0c5fc3350ull
    ));
}

// Each painted cell's sharp picture, every font's (pinned as found).
void test_sharp_pictures_are_pinned() {
    CHECK(pinned(
        "sharp own", painted_case(3, 64, false, own_letter_labels()).sharp, 0x4f6691d2d8a3c736ull
    ));
    CHECK(pinned(
        "sharp game", painted_case(3, 64, true, game_letter_labels()).sharp, 0x52208d81ac2d922dull
    ));
}

// Each painted cell's sharp picture without its glyphs (pinned as found).
void test_blank_pictures_are_pinned() {
    CHECK(pinned(
        "blank own", painted_case(3, 64, false, own_letter_labels()).blank, 0x7743501994a052e7ull
    ));
    CHECK(pinned(
        "blank game", painted_case(3, 64, true, game_letter_labels()).blank, 0x7743501994a052e7ull
    ));
}

// Each painted cell's glyph parts: their atlas squares and places (pinned as found).
void test_glyph_parts_are_pinned() {
    CHECK(pinned(
        "glyphs own", painted_case(3, 64, false, own_letter_labels()).glyphs, 0xf7259211eaf5f343ull
    ));
    CHECK(pinned(
        "glyphs game", painted_case(3, 64, true, game_letter_labels()).glyphs, 0xe318d94fad9ce463ull
    ));
}

// The atlas a dump shows, the keys drawn in (pinned as found).
void test_shown_atlas_is_pinned() {
    CHECK(pinned(
        "shown own", painted_case(3, 64, false, own_letter_labels()).shown, 0x2456fac2518c0936ull
    ));
    CHECK(pinned(
        "shown game", painted_case(3, 64, true, game_letter_labels()).shown, 0xaed57bf33cda4913ull
    ));
}

// The game font the keys take glyphs from, and its glyphs (pinned as found).
void test_glyph_font_is_pinned() {
    // No game font with the port's own letters: its hash stays 0.
    CHECK(pinned("font own", painted_case(3, 64, false, own_letter_labels()).font, 0));
    CHECK(pinned(
        "font game", painted_case(3, 64, true, game_letter_labels()).font, 0xce4326f8fae424feull
    ));
}

}  // namespace

int main() {
    labels();
    test_layout_signs_and_mixed_movement_keys();
    find();
    paint_and_restore();
    game_reloads();
    no_tabs();
    blank_keys_and_mice();
    long_labels();
    every_key();
    narrow_keys();
    sharp_pictures();
    test_glyph_atlas_squares();
    glyph_atlas();
    edge_is_opaque();
    game_letters();
    test_a_dump_changes_nothing();
    test_backspace_shows_its_cross();
    test_a_pack_font_reaches_the_keys();
    test_an_older_atlas_still_draws();
    glyphs_centred();
    test_function_keys_are_one_size();
    test_painted_texels_are_pinned();
    test_sharp_pictures_are_pinned();
    test_blank_pictures_are_pinned();
    test_glyph_parts_are_pinned();
    test_shown_atlas_is_pinned();
    test_glyph_font_is_pinned();
    std::puts("key_prompts: ok");

    return 0;
}
