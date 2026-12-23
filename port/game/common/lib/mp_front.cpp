// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The online front end on a game's native 2D layer: the canvas its screens draw on, and the C
// functions a binding calls (openrac/mp_front.h). Text is the game's own glyphs, drawn sharp from
// their distance fields; letters a font lacks are put together from a base letter and its mark, so
// Polish, Czech or Turkish names read as they are written.

#include "openrac/mp_front.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "common/c_boundary.h"
#include "common/log.h"
#include "mpui/description.h"
#include "mpui/front/front.h"
#include "mpui/front/keys.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/ui.h"

namespace {

using namespace openrac::mpui::front;

// The game's text at the menus' own proportions: a glyph's pixel is this much wider than high, in
// the square units of the front end.
constexpr float kGlyphStretch = 1.0833f;
// The heights that share a line: from the top of a capital to the foot of a "g", in font pixels.
constexpr std::uint32_t kTallest = 'A';
constexpr std::uint32_t kLowest = 'g';

// The marks a letter can carry. The fonts have the Western European ones; the others are drawn.
enum class Mark : std::uint8_t {
    NONE,
    ACUTE,
    CARON,
    DOT,
    OGONEK,
    STROKE,
    BREVE,
    MACRON,
    DOUBLE_ACUTE,
    COMMA,
    RING,
};

// A letter the fonts lack, put together from one they have.
struct Composed {
    std::uint32_t code;
    char base;
    Mark mark;
};

constexpr std::array<Composed, 62> kComposed{{
    {0x100, 'A', Mark::MACRON}, {0x101, 'a', Mark::MACRON},       {0x102, 'A', Mark::BREVE},
    {0x103, 'a', Mark::BREVE},  {0x104, 'A', Mark::OGONEK},       {0x105, 'a', Mark::OGONEK},
    {0x106, 'C', Mark::ACUTE},  {0x107, 'c', Mark::ACUTE},        {0x10C, 'C', Mark::CARON},
    {0x10D, 'c', Mark::CARON},  {0x10E, 'D', Mark::CARON},        {0x10F, 'd', Mark::CARON},
    {0x110, 'D', Mark::STROKE}, {0x111, 'd', Mark::STROKE},       {0x112, 'E', Mark::MACRON},
    {0x113, 'e', Mark::MACRON}, {0x118, 'E', Mark::OGONEK},       {0x119, 'e', Mark::OGONEK},
    {0x11A, 'E', Mark::CARON},  {0x11B, 'e', Mark::CARON},        {0x11E, 'G', Mark::BREVE},
    {0x11F, 'g', Mark::BREVE},  {0x12A, 'I', Mark::MACRON},       {0x12B, 'i', Mark::MACRON},
    {0x130, 'I', Mark::DOT},    {0x131, 'i', Mark::NONE},         {0x141, 'L', Mark::STROKE},
    {0x142, 'l', Mark::STROKE}, {0x143, 'N', Mark::ACUTE},        {0x144, 'n', Mark::ACUTE},
    {0x147, 'N', Mark::CARON},  {0x148, 'n', Mark::CARON},        {0x14C, 'O', Mark::MACRON},
    {0x14D, 'o', Mark::MACRON}, {0x150, 'O', Mark::DOUBLE_ACUTE}, {0x151, 'o', Mark::DOUBLE_ACUTE},
    {0x158, 'R', Mark::CARON},  {0x159, 'r', Mark::CARON},        {0x15A, 'S', Mark::ACUTE},
    {0x15B, 's', Mark::ACUTE},  {0x15E, 'S', Mark::COMMA},        {0x15F, 's', Mark::COMMA},
    {0x160, 'S', Mark::CARON},  {0x161, 's', Mark::CARON},        {0x162, 'T', Mark::COMMA},
    {0x163, 't', Mark::COMMA},  {0x164, 'T', Mark::CARON},        {0x165, 't', Mark::CARON},
    {0x16A, 'U', Mark::MACRON}, {0x16B, 'u', Mark::MACRON},       {0x16E, 'U', Mark::RING},
    {0x16F, 'u', Mark::RING},   {0x170, 'U', Mark::DOUBLE_ACUTE}, {0x171, 'u', Mark::DOUBLE_ACUTE},
    {0x179, 'Z', Mark::ACUTE},  {0x17A, 'z', Mark::ACUTE},        {0x17B, 'Z', Mark::DOT},
    {0x17C, 'z', Mark::DOT},    {0x17D, 'Z', Mark::CARON},        {0x17E, 'z', Mark::CARON},
    {0x2019, '\'', Mark::NONE}, {0x2013, '-', Mark::NONE},
}};

// A character as it is printed: a glyph of the font and the mark over it.
struct Letter {
    openrac_front_glyph glyph{};
    std::uint32_t code = 0;  // The character in the font.
    Mark mark = Mark::NONE;
};

// A font's measures, read once.
struct FontMeasure {
    std::unordered_map<std::uint32_t, Letter> letters;
    float top = 0.0f;   // Of the line, in font pixels.
    float high = 0.0f;  // The line's height, 0 until the font is there.
};

const openrac_front_host* g_host = nullptr;
std::array<FontMeasure, 2> g_fonts;
// The icon sheet and a plain white, as images of the game's (make_images).
openrac_game_ui_image g_icons{};
openrac_game_ui_image g_plain{};

// Returns the next character of `text` from `at`, which moves past it.
std::uint32_t next_character(std::string_view text, std::size_t& at) {
    const auto byte = [&text](std::size_t n) {
        return static_cast<unsigned char>(text[n]);
    };
    const unsigned lead = byte(at++);

    if (lead < 0x80) {
        return lead;
    }

    const int more = lead >= 0xF0 ? 3 : lead >= 0xE0 ? 2 : 1;
    std::uint32_t code = lead & (0x3Fu >> more);

    for (int n = 0; n < more && at < text.size() && (byte(at) & 0xC0u) == 0x80u; ++n) {
        code = code << 6 | (byte(at++) & 0x3Fu);
    }

    return code;
}

// Returns `code` of `font`, composed or replaced by "?" when the font does not have it.
const Letter& letter(int font, std::uint32_t code) {
    FontMeasure& measure = g_fonts[static_cast<std::size_t>(font)];
    const auto [found, fresh] = measure.letters.try_emplace(code);
    Letter& out = found->second;

    if (!fresh) {
        return out;
    }

    out.code = code;

    if (g_host->glyph(font, code, &out.glyph) != 0) {
        return out;
    }

    const auto composed =
        std::find_if(kComposed.begin(), kComposed.end(), [code](const Composed& each) {
            return each.code == code;
        });
    out.code = '?';

    if (composed != kComposed.end()) {
        out.code = static_cast<unsigned char>(composed->base);
        out.mark = composed->mark;
    }

    g_host->glyph(font, out.code, &out.glyph);

    return out;
}

// Reads the line's top and height of `font`. Returns false while the font is not loaded.
bool measure_font(int font) {
    FontMeasure& measure = g_fonts[static_cast<std::size_t>(font)];

    if (measure.high > 0.0f) {
        return true;
    }

    openrac_front_glyph tall{};
    openrac_front_glyph low{};

    if (g_host->glyph(font, kTallest, &tall) == 0 || g_host->glyph(font, kLowest, &low) == 0
        || tall.h <= 0.0f) {
        measure.letters.clear();
        return false;
    }

    measure.top = std::min(tall.rise, low.rise);
    measure.high = std::max(tall.rise + tall.h, low.rise + low.h) - measure.top;

    return measure.high > 0.0f;
}

// Memory the console kept for its kernel: the game puts nothing there, so an image of the front end
// can have its address. Only the address is used up: the 2D layer keeps a copy of the bytes.
constexpr gaddr kImageRoom = 0x00010000u;
constexpr gaddr kImageRoomEnd = 0x00100000u;
constexpr std::uint32_t kPaletteBytes = 256 * 4;
// The room's own images: the plain colour, then the icon sheet. A binding's pictures follow.
constexpr int kPlainSide = 8;
constexpr gaddr kIconRoom = kImageRoom + kPaletteBytes + kPlainSide * kPlainSide;
constexpr gaddr kPictureRoom = kIconRoom + kPaletteBytes + kIconSheet * kIconSheet;

// Gives the 2D layer the `size` bytes at `data` as what lies at `at` in the game's memory, which
// stays as it was.
void hand_over(gaddr at, const void* data, std::size_t size) {
    std::vector<std::uint8_t> before(size);
    std::memcpy(before.data(), G(at), size);
    std::memcpy(G(at), data, size);
    openrac_game_image_keep(at, static_cast<std::uint32_t>(size));
    std::memcpy(G(at), before.data(), size);
}

// Hands over an image `side` pixels square whose pixels are opacities, at `at`.
openrac_game_ui_image make_image(gaddr at, int side, const std::vector<std::uint8_t>& pixels) {
    std::vector<std::uint8_t> palette(kPaletteBytes);

    // From clear to solid. 0x80 is full for the opacity and for a colour the drawing tints.
    constexpr std::uint32_t kPlain = 0x00808080u;

    for (std::uint32_t n = 0; n < 256; ++n) {
        const std::uint32_t entry = (n + 1) / 2 << 24 | kPlain;
        std::memcpy(palette.data() + std::size_t{n} * 4, &entry, 4);
    }

    openrac_game_ui_image image{};
    image.palette = at;
    image.pixels = at + kPaletteBytes;
    image.width = image.height = static_cast<std::uint16_t>(side);
    image.bits = 8;
    hand_over(image.palette, palette.data(), palette.size());
    hand_over(image.pixels, pixels.data(), pixels.size());

    return image;
}

// Hands the 2D layer the front end's own images, once for each program the game loads.
void make_images() {
    if (g_icons.pixels != 0) {
        return;
    }

    static const std::vector<std::uint8_t> sheet = draw_icon_sheet();
    // A plain colour is drawn as a picture of one: the window stretches a fill without a picture
    // to its own sides where it touches the 4:3 picture's.
    g_plain =
        make_image(kImageRoom, kPlainSide, std::vector<std::uint8_t>(kPlainSide * kPlainSide, 255));
    g_icons = make_image(kIconRoom, kIconSheet, sheet);
}

// A colour as the 2D layer takes it: 0xAABBGGRR, 0x80 full.
std::uint32_t pack(Colour colour) {
    const float alpha = std::clamp(colour.a, 0.0f, 1.0f) * 128.0f + 0.5f;

    return static_cast<std::uint32_t>(alpha) << 24 | static_cast<std::uint32_t>(colour.b) << 16
           | static_cast<std::uint32_t>(colour.g) << 8 | colour.r;
}

// The picture on the game's 2D layer. The game draws in a 4:3 screen of its own pixels; the front
// end's units are square, and a wide picture reaches out past both sides of that screen.
class NativeCanvas final : public Canvas {
public:
    NativeCanvas() {
        openrac_ui_screen(&m_screen_w, &m_screen_h);
        m_width = std::clamp(kNarrowWidth * openrac_game_picture_wider(), kNarrowWidth, kWideWidth);
        m_x = m_screen_w / kNarrowWidth;
        m_y = m_screen_h / kPictureHeight;
        m_left = m_screen_w * 0.5f - m_width * 0.5f * m_x;
    }

    float width() const override { return m_width; }

    // A 1080 line window: a soft edge a little under half a unit wide.
    float pixel() const override { return 0.42f; }

    void quad(const Point (&corners)[4], const Colour (&colours)[4]) override {
        std::array<Point, 4> at{corners[0], corners[1], corners[2], corners[3]};

        // A clip cuts upright quads exactly. Slanted ones are only drawn inside panels, whole.
        if (m_clipped) {
            const bool upright = at[0].x == at[2].x && at[1].x == at[3].x && at[0].y == at[1].y
                                 && at[2].y == at[3].y && at[1].x > at[0].x && at[2].y > at[0].y;

            if (upright) {
                const Area whole{at[0].x, at[0].y, at[1].x - at[0].x, at[2].y - at[0].y};
                const Area kept = intersect(whole, m_clip);

                if (kept.w <= 0.0f || kept.h <= 0.0f) {
                    return;
                }

                at =
                    {Point{kept.x, kept.y},
                     {kept.right(), kept.y},
                     {kept.x, kept.bottom()},
                     {kept.right(), kept.bottom()}};
            } else if (!std::all_of(at.begin(), at.end(), [this](Point p) {
                           return p.y >= m_clip.y - 1.0f && p.y <= m_clip.bottom() + 1.0f;
                       })) {
                return;
            }
        }

        constexpr float kMiddle = 4.0f;
        openrac_ui_quad out{};
        bool shaded = false;
        out.image = g_plain;

        for (std::size_t n = 0; n < 4; ++n) {
            out.u[n] = out.v[n] = kMiddle;
            out.x[n] = to_x(at[n].x);
            out.y[n] = to_y(at[n].y);
            out.rgba[n] = pack(colours[n]);
            shaded = shaded || out.rgba[n] != out.rgba[0];
        }

        out.flags = OPENRAC_UI_NEAREST | (shaded ? OPENRAC_UI_SHADED : 0u);
        openrac_ui_draw_quad(&out);
    }

    float text_width(std::string_view text, TextStyle style) const override {
        return run(text, style, [](const Letter&, float) {});
    }

    void text(Point at, std::string_view text, TextStyle style, Colour colour) override {
        const int font = style.font == Font::WIDE ? 0 : 1;

        if (!measure_font(font)) {
            return;
        }

        const FontMeasure& measure = g_fonts[static_cast<std::size_t>(font)];
        const float scale = style.size / measure.high;
        const float across = scale * kGlyphStretch * style.across;
        run(text, style, [&](const Letter& letter, float x) {
            const openrac_front_glyph& glyph = letter.glyph;
            const Area cell{
                at.x + x,
                at.y + (glyph.rise - measure.top) * scale,
                glyph.w * across,
                glyph.h * scale
            };
            openrac_game_ui_image page{};

            if (glyph.w > 0.0f && g_host->page(font, glyph.page, &page) != 0) {
                sprite(page, cell, {glyph.u, glyph.v, glyph.w, glyph.h}, colour);
            }
            if (letter.mark != Mark::NONE) {
                draw_mark(letter, cell, style.size, colour);
            }
        });
    }

    void icon(Icon icon, const Area& area, Colour colour) override {
        if (icon != Icon::NONE) {
            sprite(g_icons, area, icon_cell(icon), colour);
        }
    }

    bool picture(const Picture& picture, const Area& area, Colour colour) override {
        openrac_game_ui_image image{};

        if (picture.id == 0 || g_host->picture == nullptr
            || g_host->picture(picture.id, &image) == 0) {
            return false;
        }

        const float w = image.width;
        const float h = image.height;
        const float rect[4] = {to_x(area.x), to_y(area.y), to_x(area.right()), to_y(area.bottom())};
        const float cell[4] = {picture.u0 * w, picture.v0 * h, picture.u1 * w, picture.v1 * h};
        // The 2D layer doubles what it multiplies: a picture in full colours takes half the tint.
        const std::uint32_t tint = picture.symbol ? pack(colour)
                                                  : pack({
                                                        static_cast<std::uint8_t>(colour.r / 2 + 1),
                                                        static_cast<std::uint8_t>(colour.g / 2 + 1),
                                                        static_cast<std::uint8_t>(colour.b / 2 + 1),
                                                        colour.a,
                                                    });
        const std::uint32_t colours[4] = {tint, tint, tint, tint};

        return openrac_ui_draw_rect(&image, rect, cell, colours, 0) != 0;
    }

    bool shape(
        int id, float pose, Colour colour, const std::function<Point(Point)>& place
    ) override {
        static openrac_front_shape shape;

        if (g_host->shape == nullptr || g_host->shape(id, pose, &shape) == 0) {
            return false;
        }

        constexpr float kMiddle = 4.0f;
        const std::uint32_t tint = pack(colour);
        openrac_ui_quad out{};
        out.image = shape.textured != 0 ? shape.image : g_plain;
        out.flags = shape.textured != 0 ? OPENRAC_UI_REPEAT : OPENRAC_UI_NEAREST;
        std::fill(std::begin(out.rgba), std::end(out.rgba), tint);

        for (int n = 0; n < shape.quads; ++n) {
            for (std::size_t c = 0; c < 4; ++c) {
                const std::size_t corner = shape.quad[n][c];
                const Point at =
                    place({shape.x[corner] * kNarrowWidth, shape.y[corner] * kPictureHeight});
                out.x[c] = to_x(at.x);
                out.y[c] = to_y(at.y);
                out.u[c] = shape.textured != 0 ? shape.u[corner] : kMiddle;
                out.v[c] = shape.textured != 0 ? shape.v[corner] : kMiddle;
            }

            openrac_ui_draw_quad(&out);
        }

        return true;
    }

    void clip(const Area* area) override {
        m_clipped = area != nullptr;

        if (area != nullptr) {
            m_clip = *area;
        }
    }

private:
    float to_x(float x) const { return m_left + x * m_x; }

    float to_y(float y) const { return y * m_y; }

    // Calls `each` with every letter of `text` and where its cell starts. Returns the width.
    template <typename Each>
    float run(std::string_view text, TextStyle style, Each&& each) const {
        const int font = style.font == Font::WIDE ? 0 : 1;

        if (!measure_font(font)) {
            return 0.0f;
        }

        const float scale = style.size / g_fonts[static_cast<std::size_t>(font)].high
                            * kGlyphStretch * style.across;
        float pen = 0.0f;
        const Letter* before = nullptr;

        for (std::size_t at = 0; at < text.size();) {
            const Letter& now = letter(font, next_character(text, at));

            // The first letter starts at the line's left edge, without its bearing.
            if (before != nullptr) {
                pen += (g_host->kerning(font, before->code, now.code) - now.glyph.bearing) * scale;
            }
            if (now.code != ' ') {
                each(now, pen);
            }

            pen += (now.glyph.w + now.glyph.advance) * scale;
            before = &now;
        }

        return pen;
    }

    // Draws `cell` of `image` over `area`, cut to the clip.
    void sprite(const openrac_game_ui_image& image, Area area, Area cell, Colour colour) {
        if (m_clipped) {
            const Area kept = intersect(area, m_clip);

            if (kept.w <= 0.0f || kept.h <= 0.0f) {
                return;
            }

            const float across = cell.w / area.w;
            const float down = cell.h / area.h;
            cell =
                {cell.x + (kept.x - area.x) * across,
                 cell.y + (kept.y - area.y) * down,
                 kept.w * across,
                 kept.h * down};
            area = kept;
        }

        openrac_ui_glyph out{};
        out.page = image;
        out.cell[0] = cell.x;
        out.cell[1] = cell.y;
        out.cell[2] = cell.right();
        out.cell[3] = cell.bottom();
        out.rect[0] = to_x(area.x);
        out.rect[1] = to_y(area.y);
        out.rect[2] = to_x(area.right());
        out.rect[3] = to_y(area.bottom());
        std::fill(std::begin(out.rgba), std::end(out.rgba), pack(colour));
        openrac_ui_draw_glyph(&out);
    }

    // Draws a letter's mark as strokes, sized by the text.
    void draw_mark(const Letter& letter, const Area& cell, float size, Colour colour) {
        const float s = size / 17.0f;
        const float middle = cell.middle_x();
        const float top = cell.y - 1.2f * s;
        const float bottom = cell.bottom() - 0.6f * s;
        const float thick = 1.5f * s;
        const auto stroke = [&](Point a, Point b) {
            const float dx = b.x - a.x;
            const float dy = b.y - a.y;
            const float length = std::max(std::sqrt(dx * dx + dy * dy), 0.01f);
            const Point side{-dy / length * thick * 0.5f, dx / length * thick * 0.5f};
            quad(
                {{a.x + side.x, a.y + side.y},
                 {b.x + side.x, b.y + side.y},
                 {a.x - side.x, a.y - side.y},
                 {b.x - side.x, b.y - side.y}},
                {colour, colour, colour, colour}
            );
        };

        switch (letter.mark) {
            case Mark::ACUTE:
                stroke({middle - 0.6f * s, top}, {middle + 1.6f * s, top - 2.6f * s});
                break;
            case Mark::DOUBLE_ACUTE:
                stroke({middle - 2.2f * s, top}, {middle - 0.6f * s, top - 2.4f * s});
                stroke({middle + 0.8f * s, top}, {middle + 2.4f * s, top - 2.4f * s});
                break;
            case Mark::CARON:
                stroke({middle - 2.0f * s, top - 2.2f * s}, {middle, top - 0.3f * s});
                stroke({middle, top - 0.3f * s}, {middle + 2.0f * s, top - 2.2f * s});
                break;
            case Mark::BREVE:
            case Mark::RING:
                stroke({middle - 2.0f * s, top - 2.0f * s}, {middle - 0.8f * s, top - 0.5f * s});
                stroke({middle - 0.8f * s, top - 0.5f * s}, {middle + 0.8f * s, top - 0.5f * s});
                stroke({middle + 0.8f * s, top - 0.5f * s}, {middle + 2.0f * s, top - 2.0f * s});
                break;
            case Mark::MACRON:
                stroke({middle - 2.2f * s, top - 1.0f * s}, {middle + 2.2f * s, top - 1.0f * s});
                break;
            case Mark::DOT:
                stroke({middle - 0.8f * s, top - 1.2f * s}, {middle + 0.8f * s, top - 1.2f * s});
                break;
            case Mark::OGONEK:
                stroke(
                    {cell.right() - 1.8f * s, bottom}, {cell.right() - 2.8f * s, bottom + 1.6f * s}
                );
                stroke(
                    {cell.right() - 2.8f * s, bottom + 1.6f * s},
                    {cell.right() - 1.0f * s, bottom + 2.4f * s}
                );
                break;
            case Mark::COMMA:
                stroke(
                    {middle + 0.4f * s, bottom + 1.0f * s}, {middle - 0.8f * s, bottom + 3.0f * s}
                );
                break;
            case Mark::STROKE: {
                // L's stroke crosses its stem; D's is short and level.
                const float stem = cell.x + (letter.code == 'l' ? cell.w * 0.5f : 1.6f * s);

                if (letter.code == 'D' || letter.code == 'd') {
                    stroke({stem - 1.8f * s, cell.middle_y()}, {stem + 2.2f * s, cell.middle_y()});
                } else {
                    stroke(
                        {stem - 2.0f * s, cell.middle_y() + 1.3f * s},
                        {stem + 2.6f * s, cell.middle_y() - 1.5f * s}
                    );
                }
                break;
            }
            case Mark::NONE:
                break;
        }
    }

    float m_screen_w = 512.0f;
    float m_screen_h = 448.0f;
    float m_width = kNarrowWidth;
    float m_x = 1.0f;  // The game's pixels in a unit, across and down.
    float m_y = 1.0f;
    float m_left = 0.0f;  // The picture's left edge in the game's pixels.
    bool m_clipped = false;
    Area m_clip;
};

Front& front() {
    static Front instance;
    return instance;
}

// The pointer's shares of the 4:3 picture as a point of the front end's.
Point pointer_place(const openrac_front_input& input) {
    const float width =
        std::clamp(kNarrowWidth * openrac_game_picture_wider(), kNarrowWidth, kWideWidth);

    return {input.x * kNarrowWidth + (width - kNarrowWidth) * 0.5f, input.y * kPictureHeight};
}

Input read_input(const openrac_front_input& in) {
    Input out;
    out.seconds = std::clamp(in.seconds, 0.0f, 0.1f);
    out.device = static_cast<Device>(std::clamp(in.device, 0, 3));
    out.presses = in.presses;
    out.held = in.held;
    out.edits = in.edits;
    out.has_pointer = in.has_pointer != 0;
    out.touch = in.touch != 0;
    out.pointer_moved = in.pointer_moved != 0;
    out.pointer_down = in.pointer_down != 0;
    out.pointer_pressed = in.pointer_pressed != 0;
    out.pointer_released = in.pointer_released != 0;
    out.pointer = pointer_place(in);
    out.wheel = in.wheel;
    out.extend = in.extend != 0;
    out.has_keyboard = in.has_keyboard != 0;
    out.typed = in.typed != nullptr ? in.typed : "";

    return out;
}

}  // namespace

extern "C" {

void openrac_front_install(const openrac_front_host* host) {
    g_host = host;
}

void openrac_front_program_changed(void) {
    g_fonts = {};
    g_icons = g_plain = {};
}

uint32_t openrac_front_key_press(int usage) {
    return key_press(usage);
}

uint32_t openrac_front_image_room(uint32_t* bytes) {
    *bytes = kImageRoomEnd - kPictureRoom;

    return kPictureRoom;
}

void openrac_front_hand_over(uint32_t at, const void* data, uint32_t bytes) {
    openrac::c_boundary::call("mp_front", [&] {
        if (at >= kPictureRoom && at <= kImageRoomEnd && bytes <= kImageRoomEnd - at) {
            hand_over(at, data, bytes);
        }
    });
}

uint32_t openrac_front_frame(const openrac_front_state* state, const openrac_front_input* input) {
    return openrac::c_boundary::call("mp_front", std::uint32_t{0}, [&]() -> std::uint32_t {
        if (g_host == nullptr || state == nullptr || input == nullptr) {
            return 0;
        }

        make_images();
        NativeCanvas canvas;

        if (g_host->spread != nullptr) {
            g_host->spread(1);
        }

        front().frame(canvas, *state, read_input(*input));

        if (g_host->spread != nullptr) {
            g_host->spread(0);
        }

        return front().take_sounds();
    });
}

int openrac_front_take(openrac_front_command* out) {
    return openrac::c_boundary::call("mp_front", 0, [&] {
        return out != nullptr && front().take(*out) ? 1 : 0;
    });
}

void openrac_front_open(int screen) {
    openrac::c_boundary::call("mp_front", [&] { front().open(screen); });
}

int openrac_front_screen(void) {
    return front().screen();
}

int openrac_front_editing(void) {
    return front().editing() ? 1 : 0;
}

int openrac_front_describe(const char* json, size_t size) {
    return openrac::c_boundary::call("mp_front", 0, [&] {
        if (json == nullptr) {
            front().forget_description();
            return 1;
        }

        auto description = openrac::mpui::parse_description({json, size});

        if (!description) {
            openrac::log::warn("online menus: {}", description.error().message);
            return 0;
        }

        front().describe(*std::move(description));
        return 1;
    });
}

void openrac_front_reset(void) {
    openrac::c_boundary::call("mp_front", [&] { front().reset(); });
}

}  // extern "C"
