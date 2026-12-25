// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "mpui/front/chrome.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>

namespace openrac::mpui::front {
namespace {

// The game's shapes: the frame of its screens, in poses that make room for a longer title, and the
// panel of its popups. Each is an amber field, two sets of gold lines and lit traces.
struct Shapes {
    int field;
    int lines;
    int inner_lines;
    int traces;
};

constexpr Shapes kFrame{0x35, 0x33, 0x34, 0x36};
constexpr Shapes kPopupPanel{0x3F, 0x3D, 0x3E, 0x40};

// The middle of the picture, down.
constexpr float kMiddleY = kPictureHeight * 0.5f;
// The main panel, and the bands inside the two plates (the game's places).
constexpr float kPanelSide = 46.1f;
constexpr float kPanelTop = 56.0f;
constexpr float kPanelBottom = 392.0f;
constexpr float kPanelMargin = 7.0f;
constexpr float kTitleTop = 22.1f;
constexpr float kTitleBottom = 41.5f;
constexpr float kFootTop = 406.5f;
constexpr float kFootBottom = 425.9f;
// Where the foot's three bands meet, from the middle.
constexpr float kFootMiddle = 113.2f;
constexpr float kFootSide = 119.0f;
constexpr float kFootEnd = 275.4f;

// The gap the title's traces leave, from the middle to one side, in three of the frame's poses.
constexpr std::array<Point, 3> kTitlePoses{{{6.0f, 16.8f}, {8.1f, 70.1f}, {11.0f, 162.9f}}};
constexpr float kTitleRoom = 13.0f;  // Between the title and a trace.

// The popup's panel in the pose used, from its middle: its sides, its top and its bottom.
constexpr float kPopupPose = 0.62f;
constexpr float kPopupSide = 148.8f;
constexpr float kPopupTop = -105.7f;
constexpr float kPopupBottom = 107.9f;
// The bands at a popup's top and bottom, from its edges.
constexpr float kBandEdge = 7.7f;
constexpr float kBandHigh = 28.0f;

// Returns how far a point `x` from the frame's middle moves out when the picture is `extra` wider
// at each side: the corners whole, what lies between them by its share.
float widen(float x, float extra, float hold) {
    constexpr float kCorner = 205.0f;
    const float share = std::abs(x) >= kCorner ? 1.0f : hold > 0.0f ? hold : std::abs(x) / kCorner;

    return x < 0.0f ? -extra * share : x > 0.0f ? extra * share : 0.0f;
}

// How much of the picture's extra width the traces beside the title take.
constexpr float kTitleHold = 0.3f;

// Returns the frame's pose whose title gap is `half` on either side of the middle.
float title_pose(float half) {
    for (std::size_t n = 1; n < kTitlePoses.size(); ++n) {
        const Point low = kTitlePoses[n - 1];
        const Point high = kTitlePoses[n];

        if (half <= high.y) {
            const float share = std::max(0.0f, (half - low.y) / (high.y - low.y));
            return low.x + (high.x - low.x) * share;
        }
    }

    return kTitlePoses.back().x;
}

// Draws the four parts of `shapes`, over black where `solid`.
void draw_shapes(
    Painter& paint,
    const Shapes& shapes,
    float pose,
    bool solid,
    const std::function<Point(Point)>& place
) {
    if (solid) {
        paint.menu_shape(shapes.field, pose, Colour{0, 0, 0, 1.0f}, place);
    }

    paint.menu_shape(shapes.field, pose, theme::kPanel, place);
    paint.menu_shape(shapes.traces, pose, theme::kLineHot, place);
    paint.menu_shape(shapes.lines, pose, theme::kLine, place);
    paint.menu_shape(shapes.inner_lines, pose, theme::kLine, place);
}

}  // namespace

Frame frame_places(float width) {
    const float extra = (width - kNarrowWidth) * 0.5f;
    const float middle = width * 0.5f;
    const float high = kFootBottom - kFootTop;
    const float side = kFootSide + widen(kFootSide, extra, 0.0f);
    const float half = kFootMiddle + widen(kFootMiddle, extra, 0.0f);
    const float end = kFootEnd + extra;
    Frame out;
    out.body = Area{kPanelSide, kPanelTop, width - 2.0f * kPanelSide, kPanelBottom - kPanelTop}
                   .inset(kPanelMargin, kPanelMargin);
    out.hint_left = {middle - end, kFootTop, end - side, high};
    out.hint_middle = {middle - half, kFootTop, 2.0f * half, high};
    out.hint_right = {middle + side, kFootTop, end - side, high};

    return out;
}

Frame draw_frame(Ui& ui, std::string_view title) {
    Painter& paint = ui.paint();
    const float width = paint.picture().w;
    const float extra = (width - kNarrowWidth) * 0.5f;
    const Frame places = frame_places(width);
    const TextStyle style{Font::WIDE, theme::kTitle};
    const float half = paint.width(title, style) * 0.5f + kTitleRoom - extra * kTitleHold;
    // The traces make way for the title, as the game's frame does.
    const float pose = ui.glide(make_id("frame pose"), title_pose(half), theme::kEase);
    draw_shapes(paint, kFrame, pose, false, [extra, width](Point p) {
        const bool plate = p.y < -170.0f;
        return Point{
            width * 0.5f + p.x + widen(p.x, extra, plate ? kTitleHold : 0.0f), kMiddleY + p.y
        };
    });

    const Area panel{kPanelSide, kPanelTop, width - 2.0f * kPanelSide, kPanelBottom - kPanelTop};
    paint.fill(panel, theme::kPanel);
    paint.outline(panel, theme::kLine);
    paint.text(
        {kPanelSide, kTitleTop, width - 2.0f * kPanelSide, kTitleBottom - kTitleTop},
        title,
        style,
        theme::kGold,
        Align::CENTRE
    );

    return places;
}

Area draw_popup_frame(Ui& ui, const Area& box, std::string_view title) {
    Painter& paint = ui.paint();
    const float extra = box.w * 0.5f - kPopupSide;
    draw_shapes(paint, kPopupPanel, kPopupPose, true, [&box, extra](Point p) {
        return Point{
            box.middle_x() + p.x
                + (p.x < -1.0f  ? -extra
                   : p.x > 1.0f ? extra
                                : 0.0f),
            p.y < 0.0f ? box.y + p.y - kPopupTop : box.bottom() + p.y - kPopupBottom
        };
    });

    const Area band{box.x + 24.0f, box.y + kBandEdge, box.w - 48.0f, kBandHigh};
    paint.text(band, title, {Font::WIDE, theme::kHeading}, theme::kGold, Align::CENTRE);
    Area inside = box.inset(kPopupInset, 0.0f);
    inside.cut_top(kBandEdge + kBandHigh + 11.0f);
    inside.cut_bottom(kBandEdge + kBandHigh + 10.0f);

    return inside;
}

Area draw_box(Ui& ui, const Area& area) {
    ui.paint().outline(area, theme::kLine);

    return area.inset(theme::kPad * 0.75f, theme::kPad * 0.6f);
}

Area draw_text_box(Ui& ui, const Area& area) {
    return draw_box(ui, area).inset(theme::kPad * 0.5f, 0.0f);
}

CommandBox::CommandBox(Ui& ui, const Area& area, int count)
    : m_left(area),
      m_high(area.h / static_cast<float>(count)) {
    ui.paint().outline(area, theme::kLine);
}

float CommandBox::height(int count) {
    return static_cast<float>(count) * (theme::kRow + 2.0f);
}

Area draw_heading(Ui& ui, Area area, std::string_view label, std::string_view count, Align align) {
    Painter& paint = ui.paint();
    const Area line = area.cut_top(theme::kRow);
    Area words = line.inset(theme::kPad * 0.5f, 0.0f);

    if (!count.empty()) {
        const TextStyle small{Font::PLAIN, theme::kSmall};
        const float wide = paint.width(count, small);
        paint.text(words.cut_right(wide + 2.0f), count, small, theme::kMuted, Align::RIGHT);
        words.cut_right(6.0f);
    }

    paint.text(
        words,
        label,
        {Font::WIDE, theme::kHeading},
        theme::kGold,
        count.empty() ? align : Align::LEFT
    );
    paint.rule(line);
    area.cut_top(2.0f);

    return area;
}

}  // namespace openrac::mpui::front
