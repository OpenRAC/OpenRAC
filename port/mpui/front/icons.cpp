// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "mpui/front/icons.h"

#include <cstddef>
#include <iterator>
#include <memory>
#include <string>

#include "nanosvg.h"
#include "nanosvgrast.h"

namespace openrac::mpui::front {
namespace {

// Each icon's shapes on a 24 by 24 grid, stroked in white 2 units wide with round ends unless a
// shape says otherwise; `F` fills a shape and leaves its stroke out. A black shape cuts a hole.
#define F "fill='#fff' stroke='none' "
constexpr const char* kShapes[] = {
    "",
    // COMPUTER
    "<rect x='3' y='4' width='18' height='12' rx='1.5'/><path d='M12 16v4M8 20h8'/>",
    // PHONE
    "<rect x='7' y='2.5' width='10' height='19' rx='2'/><path d='M11 18.5h2'/>",
    // HANDHELD
    "<rect x='1.5' y='6.5' width='21' height='11' rx='3'/><rect x='7' y='9' width='10' height='6' "
    "rx='.5'/><path d='M4.3 10.5v.1M19.7 10.5v.1'/>",
    // UNKNOWN_DEVICE
    "<rect x='4' y='4' width='16' height='16' rx='2'/><path d='M9.6 9.6a2.4 2.4 0 1 1 3.6 "
    "2.1c-.8.5-1.2"
    " 1-1.2 1.8M12 16.4v.1'/>",
    // HIDDEN
    "<path d='M3 12s3.5-6 9-6 9 6 9 6-3.5 6-9 6-9-6-9-6zM4 20 20 4'/>",
    // PAD
    "<path " F "d='M7.5 6.5h9c2.6 0 4.2 1.9 4.8 4.6l1 4.7c.4 2.1-.7 3.4-2.2 3.4-1.2 0-2-.6-2.7-1.7"
    "L16 15.5H8l-1.4 2c-.7 1.1-1.5 1.7-2.7 1.7-1.5 0-2.6-1.3-2.2-3.4l1-4.7"
    "c.6-2.7 2.2-4.6 4.8-4.6z'/><path stroke='#000' stroke-width='1.7' "
    "d='M8.3 9v4M6.3 11h4M15.2 12.3v.1M17.4 10v.1'/>",
    // KEYBOARD
    "<rect x='1.5' y='7' width='14' height='10' rx='1.5'/><path stroke-width='1.5' "
    "d='M4.5 10.3v.1M7.2 10.3v.1M9.9 10.3v.1M12.5 10.3v.1M5.5 13.8h6'/>"
    "<rect x='17.7' y='7' width='5' height='10' rx='2.5'/><path stroke-width='1.3' d='M20.2 "
    "9.5v1.5'/>",
    // TOUCH
    "<path d='M9.5 12V5.7a1.7 1.7 0 0 1 3.4 0V11l4.9 1.1c1.2.3 1.9 1.3 1.7 2.5l-.7 4"
    "c-.2 1.3-1.2 2.4-2.6 2.4h-4c-1 0-1.9-.5-2.4-1.3L6 14.6c-.9-1.5 1-2.9 2.2-1.7z'/>"
    "<path stroke-width='1.5' d='M6.3 6.7a5 5 0 0 1 9.8 0'/>",
    // LOCK
    "<rect " F
    "x='5' y='10.5' width='14' height='10' rx='1.8'/><path d='M8 10.5V7.5a4 4 0 0 1 8 0v3'/>",
    // STAR
    "<path " F "d='M12 2.5l2.9 6 6.6.9-4.8 4.6 1.2 6.5L12 17.4l-5.9 3.1 1.2-6.5L2.5 9.4l6.6-.9z'/>",
    // STAR_EMPTY
    "<path stroke-width='1.6' d='M12 3.5l2.6 5.4 5.9.8-4.3 4.1 1.1 5.9L12 16.9l-5.3 2.8"
    " 1.1-5.9L3.5 9.7l5.9-.8z'/>",
    // CROWN
    "<path " F "d='M3 7.5l4.7 3.6L12 4.5l4.3 6.6L21 7.5l-1.8 9.3H4.8zM4.8 18.3h14.4v1.9H4.8z'/>",
    // SHIELD
    "<path " F
    "d='M12 2.5l8 3v5.7c0 4.9-3.3 8.7-8 10.3-4.7-1.6-8-5.4-8-10.3V5.5z'/><path stroke='#000'"
    " d='M8.3 12l2.6 2.6 4.8-5.2'/>",
    // TALKING
    "<path d='M3.5 10.5v3M7.7 7.5v9M12 4v16M16.3 7.5v9M20.5 10.5v3'/>",
    // MICROPHONE
    "<rect " F
    "x='8.5' y='2.5' width='7' height='12' rx='3.5'/><path d='M5.5 11.5a6.5 6.5 0 0 0 13 0"
    "M12 18v3.5M8.5 21.5h7'/>",
    // MICROPHONE_OFF
    "<rect " F
    "x='8.5' y='2.5' width='7' height='12' rx='3.5'/><path d='M5.5 11.5a6.5 6.5 0 0 0 13 0"
    "M12 18v3.5M8.5 21.5h7'/><path stroke='#000' stroke-width='5' d='M4 3l16 18'/><path d='M4 3l16 "
    "18'/>",
    // SPEAKER
    "<path " F
    "d='M3 9h4l5.5-4.5v15L7 15H3z'/><path d='M16 9a4.3 4.3 0 0 1 0 6M18.8 6.2a8.3 8.3 0 0 1"
    " 0 11.6'/>",
    // SPEAKER_OFF
    "<path " F "d='M3 9h4l5.5-4.5v15L7 15H3z'/><path d='M16.3 9.3l5.4 5.4M21.7 9.3l-5.4 5.4'/>",
    // FRIEND
    "<circle " F "cx='12' cy='7.5' r='4.3'/><path " F
    "d='M3.5 20.5c0-4.7 3.8-7.3 8.5-7.3s8.5 2.6 8.5 7.3z'/>",
    // FRIEND_ADD
    "<circle " F "cx='9' cy='7.5' r='4'/><path " F
    "d='M1.5 20c0-4.3 3.3-6.8 7.5-6.8s7.5 2.5 7.5 6.8z'/>"
    "<path d='M19.5 6v6M16.5 9h6'/>",
    // PEOPLE
    "<circle " F "cx='8' cy='8' r='3.6'/><path " F
    "d='M1 19.5c0-4 3-6.2 7-6.2s7 2.2 7 6.2z'/><circle " F "cx='17' cy='8.8' r='2.9'/><path " F
    "d='M16.7 19.5h6.3c0-3.6-2.3-5.7-6-5.7-.7 0-1.3.1-1.9.2"
    " 1 1.4 1.6 3.2 1.6 5.5z'/>",
    // CHECK
    "<path stroke-width='3' d='M4.5 12.5l5 5 10-11'/>",
    // CLOSE
    "<path stroke-width='3' d='M6 6l12 12M18 6L6 18'/>",
    // CHAT
    "<path d='M4 4.5h16a1.5 1.5 0 0 1 1.5 1.5v9.5A1.5 1.5 0 0 1 20 17h-8.5L7 21v-4H4a1.5 1.5 0 0"
    " 1-1.5-1.5V6A1.5 1.5 0 0 1 4 4.5z'/><path d='M7.5 9h9M7.5 12.5h5.5'/>",
    // MAIL
    "<rect x='2.5' y='5' width='19' height='14' rx='1.5'/><path d='M3 6.5l9 7 9-7'/>",
    // CLOCK
    "<circle cx='12' cy='12' r='9'/><path d='M12 6.5V12l3.8 2.5'/>",
    // MAP
    "<path d='M3 6l6-2.5 6 2.5 6-2.5V18l-6 2.5L9 18l-6 2.5zM9 3.5V18M15 6v14.5'/>",
    // TROPHY
    "<path " F
    "d='M7 3h10v7a5 5 0 0 1-10 0zM10.8 14h2.4v4h-2.4zM7.5 18h9v2.5h-9z'/><path d='M7 5H3.5c0 3.5"
    " 1.3 5.5 4 6M17 5h3.5c0 3.5-1.3 5.5-4 6'/>",
    // REFRESH
    "<path d='M20 12a8 8 0 1 1-2.4-5.7'/><path " F "d='M21.5 2.5v6.7h-6.7z'/>",
    // SEARCH
    "<circle cx='10.5' cy='10.5' r='6.5'/><path stroke-width='2.6' d='M15.5 15.5L21 21'/>",
    // GEAR
    "<circle cx='12' cy='12' r='5.7' stroke-width='3.2'/><path stroke-width='3' d='M12 2.5v2.5M12 "
    "19v2.5M2.5"
    " 12H5M19 12h2.5M5.3 5.3L7 7M17 17l1.7 1.7M18.7 5.3L17 7M7 17l-1.7 1.7'/>",
    // GLOBE
    "<circle cx='12' cy='12' r='9'/><path d='M3 12h18M12 3c5 5 5 13 0 18M12 3c-5 5-5 13 0 18'/>",
    // WARNING
    "<path " F
    "d='M12 2.5l10.5 18.5h-21z'/><path stroke='#000' stroke-width='2.2' d='M12 9v5.5M12 17.6v.1'/>",
    // INFO
    "<circle " F
    "cx='12' cy='12' r='10'/><path stroke='#000' stroke-width='2.4' d='M12 11v6M12 7.3v.1'/>",
    // FLAG
    "<path d='M5 21.5V3'/><path " F "d='M5 3.5c4-2 7 2 14 0v10c-7 2-10-2-14 0z'/>",
    // TARGET
    "<circle cx='12' cy='12' r='7'/><path d='M12 1.5v6M12 16.5v6M1.5 12h6M16.5 12h6'/>",
    // LEFT, RIGHT, UP, DOWN
    "<path " F "d='M16.5 4v16L6 12z'/>",
    "<path " F "d='M7.5 4v16L18 12z'/>",
    "<path " F "d='M4 16.5h16L12 6z'/>",
    "<path " F "d='M4 7.5h16L12 18z'/>",
    // PLAY
    "<path " F "d='M6 3.5v17L20.5 12z'/>",
    // EYE
    "<path d='M2.5 12s3.5-6.5 9.5-6.5S21.5 12 21.5 12s-3.5 6.5-9.5 6.5S2.5 12 2.5 12z'/><circle " F
    "cx='12' cy='12' r='3'/>",
    // BLOCK
    "<circle cx='12' cy='12' r='8.7' stroke-width='2.5'/><path stroke-width='2.5' d='M6 6l12 12'/>",
    // PIN
    "<path " F "d='M12 2a7 7 0 0 1 7 7c0 4.8-4.7 8.7-7 13-2.3-4.3-7-8.2-7-13a7 7 0 0 1 "
    "7-7z'/><circle fill='#000'"
    " stroke='none' cx='12' cy='9' r='2.7'/>",
    // BOLT
    "<path " F "d='M13.5 1.5L4.5 14H11l-1.5 8.5 9-12.5H12z'/>",
    // VEHICLE
    "<path " F
    "d='M2 13l3-1.5L8 7h7l3 4.5 4 1.5v4H2z'/><circle fill='#000' cx='7' cy='17' r='2.7'/><circle"
    " fill='#000' cx='17' cy='17' r='2.7'/>",
    // HOURGLASS
    "<path d='M6 3h12M6 21h12M7.5 3v3.5c0 3 9 7.5 9 11V21M16.5 3v3.5c0 3-9 7.5-9 11V21'/>",
    // LINK
    "<path d='M10 14a4.5 4.5 0 0 0 6.5 0l3-3A4.6 4.6 0 0 0 13 4.5L11.5 6M14 10a4.5 4.5 0 0 0-6.5 "
    "0l-3 3"
    "a4.6 4.6 0 0 0 6.5 6.5l1.5-1.5'/>",
    // PENCIL
    "<path d='M4 20l1-4.5L16.5 4l3.5 3.5L8.5 19zM14 6.5l3.5 3.5'/>",
    // EXIT
    "<path d='M13 4H5v16h8M10 12h11M17 8l4 4-4 4'/>",
    // PLUS
    "<path stroke-width='3' d='M12 4.5v15M4.5 12h15'/>",
    // SEND
    "<path " F "d='M2.5 3.5L22 12 2.5 20.5l3-7L14 12 5.5 10.5z'/>",
    // SHIFT
    "<path d='M12 3.5L4 12h4v7.5h8V12h4z'/>",
    // BACKSPACE
    "<path d='M8 5h13v14H8l-6-7zM11.5 9l6 6M17.5 9l-6 6'/>",
    // CROSS_BUTTON, CIRCLE_BUTTON, TRIANGLE_BUTTON, SQUARE_BUTTON
    "<path stroke-width='2.6' d='M6.5 6.5l11 11M17.5 6.5l-11 11'/>",
    "<circle stroke-width='2.6' cx='12' cy='12' r='6.3'/>",
    "<path stroke-width='2.6' d='M12 5l7.2 12.5H4.8z'/>",
    "<rect stroke-width='2.6' x='6' y='6' width='12' height='12'/>",
    // MOUSE_LEFT
    "<rect x='6' y='2.5' width='12' height='19' rx='6'/><path d='M12 3v7.5M6 10.5h12'/><path " F
    "d='M11.5 3v7h-5V8.5C6.5 5.5 8.5 3.2 11.5 3z'/>",
};
#undef F

static_assert(std::size(kShapes) == static_cast<std::size_t>(Icon::COUNT));
static_assert(std::size(kShapes) <= kIconsAcross * kIconsAcross);

struct ImageDeleter {
    void operator()(NSVGimage* image) const { nsvgDelete(image); }
};

struct RasterizerDeleter {
    void operator()(NSVGrasterizer* rasterizer) const { nsvgDeleteRasterizer(rasterizer); }
};

}  // namespace

std::vector<std::uint8_t> draw_icon_sheet() {
    std::vector<std::uint8_t> sheet(static_cast<std::size_t>(kIconSheet) * kIconSheet);
    const std::unique_ptr<NSVGrasterizer, RasterizerDeleter> rasterizer(nsvgCreateRasterizer());

    // Without memory for the rasterizer every icon stays blank.
    if (!rasterizer) {
        return sheet;
    }

    // A margin of blank pixels keeps one icon's soft edge out of the next one's cell.
    constexpr int kMargin = 4;
    constexpr int kInner = kIconCell - 2 * kMargin;
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(kInner) * kInner * 4);

    for (std::size_t n = 1; n < std::size(kShapes); ++n) {
        // nanosvg writes into the text it parses.
        std::string svg =
            "<svg xmlns='http://www.w3.org/2000/svg' width='24' height='24' viewBox='0 0 24 24'>"
            "<g fill='none' stroke='#fff' stroke-width='2' stroke-linecap='round' "
            "stroke-linejoin='round'>";
        svg += kShapes[n];
        svg += "</g></svg>";
        const std::unique_ptr<NSVGimage, ImageDeleter> image(nsvgParse(svg.data(), "px", 96.0f));

        if (!image) {
            continue;
        }

        std::fill(pixels.begin(), pixels.end(), std::uint8_t{0});
        nsvgRasterize(
            rasterizer.get(),
            image.get(),
            0.0f,
            0.0f,
            static_cast<float>(kInner) / 24.0f,
            pixels.data(),
            kInner,
            kInner,
            kInner * 4
        );
        const int left = static_cast<int>(n) % kIconsAcross * kIconCell + kMargin;
        const int top = static_cast<int>(n) / kIconsAcross * kIconCell + kMargin;

        for (int y = 0; y < kInner; ++y) {
            for (int x = 0; x < kInner; ++x) {
                const std::uint8_t* p = &pixels[static_cast<std::size_t>(y * kInner + x) * 4];
                // A black shape is a hole cut in the white one under it, so what counts is the
                // light that is left.
                sheet[static_cast<std::size_t>((top + y) * kIconSheet + left + x)] =
                    static_cast<std::uint8_t>(p[0] * p[3] / 255);
            }
        }
    }

    return sheet;
}

Area icon_cell(Icon icon) {
    const int n = static_cast<int>(icon);
    return {
        static_cast<float>(n % kIconsAcross * kIconCell),
        static_cast<float>(n / kIconsAcross * kIconCell),
        static_cast<float>(kIconCell),
        static_cast<float>(kIconCell)
    };
}

}  // namespace openrac::mpui::front
