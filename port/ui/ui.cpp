// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The 2D layer's core (openrac/ui.h): records the quads the games' 2D routines hand it through the
// frame recorder, in the game's screen pixels, with images named by the game's own memory.

#include "openrac/ui.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <optional>

#include "openrac/frame.h"

namespace {

const openrac_ui_adapter* g_adapter = nullptr;

// The public fallback screen keeps recordings usable while an adapter is not ready.
constexpr float kDefaultScreenWidth = 512.0f;
constexpr float kDefaultScreenHeight = 448.0f;

// The flags a caller gives a quad.
constexpr std::uint32_t kQuadFlags =
    OPENRAC_UI_FLAT | OPENRAC_UI_SHADED | OPENRAC_UI_NEAREST | OPENRAC_UI_REPEAT | OPENRAC_UI_MASK;

// The HUD's placement in effect (openrac_ui_place_begin): its width, its number, how deep.
float g_side = 0.0f;
std::uint32_t g_place = 0;
int g_place_depth = 0;
// The placement is held (openrac_ui_place_hold): its items stay.
bool g_place_held = false;

// Its items go up or down but not across (openrac_ui_place_hold_across).
bool g_place_across_held = false;

// The line of text being drawn (openrac_ui_line_begin): its number, how deep.
std::uint32_t g_line = 0;
int g_line_depth = 0;

// The split-screen view drawn into (openrac_ui_view), and the scissor in it.
std::optional<openrac_ui_split_view> g_view;
std::optional<std::array<float, 4>> g_view_cut;

// How far inside the canvas's edge an item may end and still cover it: the games' covers run half
// a pixel short.
constexpr float kCoverSlack = 1.0f;

// Returns where the canvas coordinate `v` lies in the view: `axis` 0 across, 1 down.
float in_view(float v, int axis) {
    const float middle = (g_view->rect[axis] + g_view->rect[axis + 2]) * 0.5f;
    const float from = (g_view->canvas[axis] + g_view->canvas[axis + 2]) * 0.5f;

    return middle + (v - from) * g_view->scale;
}

// Returns whether the item covers the whole canvas.
bool covers_canvas(const openrac_game_ui_item& item) {
    const auto [x0, x1] = std::minmax_element(std::begin(item.x), std::end(item.x));
    const auto [y0, y1] = std::minmax_element(std::begin(item.y), std::end(item.y));
    const float* const canvas = g_view->canvas;

    return *x0 <= canvas[0] + kCoverSlack && *x1 >= canvas[2] - kCoverSlack
           && *y0 <= canvas[1] + kCoverSlack && *y1 >= canvas[3] - kCoverSlack;
}

// Puts an item of the view's canvas in the view's place on the screen.
void put_in_view(openrac_game_ui_item& item) {
    const openrac_ui_split_view& view = *g_view;

    item.flags |= OPENRAC_UI_VIEW;
    std::copy(std::begin(view.rect), std::end(view.rect), item.view);

    // A cover of the whole canvas covers the view: its edges go to the view's.
    if ((item.flags & OPENRAC_UI_GLYPH) == 0 && covers_canvas(item)) {
        // Each corner, by which half of the canvas it is in.
        for (int i = 0; i < 4; ++i) {
            const float x = (view.canvas[0] + view.canvas[2]) * 0.5f;
            const float y = (view.canvas[1] + view.canvas[3]) * 0.5f;

            item.x[i] = item.x[i] < x ? view.rect[0] : view.rect[2];
            item.y[i] = item.y[i] < y ? view.rect[1] : view.rect[3];
        }

        return;
    }

    // Every corner, by its place in the canvas.
    for (int i = 0; i < 4; ++i) {
        item.x[i] = in_view(item.x[i], 0);
        item.y[i] = in_view(item.y[i], 1);
    }

    // The scissor goes with the item, which the painter cuts before it moves out.
    if (g_view_cut) {
        item.flags |= OPENRAC_UI_CLIP;

        // Left, top, right and bottom.
        for (int i = 0; i < 4; ++i) {
            item.clip[i] = in_view((*g_view_cut)[static_cast<std::size_t>(i)], i & 1);
        }
    }

    // An element of the HUD goes out towards the view's edges.
    if (g_place_depth > 0 && !g_place_held) {
        // Items held across are elements of their own: they must not join those that go out.
        constexpr std::uint32_t kHeldAcross = 0x80000000u;

        item.side = g_place_across_held ? 0.0f : view.side;
        item.down = view.down;
        item.place = g_place_across_held ? g_place | kHeldAcross : g_place;
    }
}

// An item to the recorder, with the placement in effect.
int record(openrac_game_ui_item& item) {
    item.line = g_line_depth > 0 ? g_line : 0;

    // In a split-screen view the view says where things go.
    if (g_view) {
        put_in_view(item);
        return openrac_frame_ui_item(&item);
    }

    if (g_place_depth > 0 && !g_place_held && !g_place_across_held && g_side != 0.0f) {
        item.side = g_side;
        item.place = g_place;
    }

    return openrac_frame_ui_item(&item);
}

// An axis-aligned quad over `rect` with the texels of `cell`, as a strip.
void place(openrac_game_ui_item& item, const float rect[4], const float cell[4]) {
    item.x[0] = item.x[2] = rect[0];
    item.x[1] = item.x[3] = rect[2];
    item.y[0] = item.y[1] = rect[1];
    item.y[2] = item.y[3] = rect[3];
    item.u[0] = item.u[2] = cell[0];
    item.u[1] = item.u[3] = cell[2];
    item.v[0] = item.v[1] = cell[1];
    item.v[2] = item.v[3] = cell[3];
}

}  // namespace

extern "C" {

void openrac_ui_set_adapter(const openrac_ui_adapter* adapter) {
    g_adapter = adapter;
}

void openrac_ui_screen(float* width, float* height) {
    *width = kDefaultScreenWidth;
    *height = kDefaultScreenHeight;

    if (g_adapter != nullptr && g_adapter->screen != nullptr) {
        g_adapter->screen(width, height);
    }

    // Program loading can leave an adapter unready; scaling must not divide by zero or use NaN.
    if (!std::isfinite(*width) || *width <= 0.0f) {
        *width = kDefaultScreenWidth;
    }

    // Validate each dimension independently so a usable width does not hide an invalid height.
    if (!std::isfinite(*height) || *height <= 0.0f) {
        *height = kDefaultScreenHeight;
    }
}

int openrac_ui_draw_glyph(const openrac_ui_glyph* glyph) {
    openrac_game_ui_item item;

    std::memset(&item, 0, sizeof(item));
    place(item, glyph->rect, glyph->cell);
    std::memcpy(item.rgba, glyph->rgba, sizeof(item.rgba));
    item.flags = OPENRAC_UI_GLYPH;
    item.image = glyph->page;
    openrac_ui_screen(&item.screen_width, &item.screen_height);

    return record(item);
}

int openrac_ui_draw_quad(const openrac_ui_quad* quad) {
    openrac_game_ui_item item;

    std::memset(&item, 0, sizeof(item));
    std::memcpy(item.x, quad->x, sizeof(item.x));
    std::memcpy(item.y, quad->y, sizeof(item.y));
    std::memcpy(item.u, quad->u, sizeof(item.u));
    std::memcpy(item.v, quad->v, sizeof(item.v));
    std::memcpy(item.rgba, quad->rgba, sizeof(item.rgba));
    item.flags = quad->flags & kQuadFlags;

    if ((item.flags & OPENRAC_UI_FLAT) == 0) {
        item.image = quad->image;
    }

    openrac_ui_screen(&item.screen_width, &item.screen_height);

    return record(item);
}

int openrac_ui_draw_rect(
    const openrac_game_ui_image* image,
    const float rect[4],
    const float cell[4],
    const uint32_t rgba[4],
    uint32_t flags
) {
    openrac_game_ui_item item;

    std::memset(&item, 0, sizeof(item));
    const float none[4] = {0.0f, 0.0f, 0.0f, 0.0f};

    place(item, rect, cell != nullptr ? cell : none);
    std::memcpy(item.rgba, rgba, sizeof(item.rgba));
    item.flags = flags & kQuadFlags;

    if (image != nullptr && (item.flags & OPENRAC_UI_FLAT) == 0) {
        item.image = *image;
    } else {
        item.flags |= OPENRAC_UI_FLAT;
    }

    openrac_ui_screen(&item.screen_width, &item.screen_height);

    return record(item);
}

void openrac_ui_scissor(const float* rect) {
    // In a split-screen view the scissor goes with each item (put_in_view).
    if (g_view) {
        // No rectangle ends it.
        if (rect == nullptr) {
            g_view_cut.reset();
        } else {
            g_view_cut = std::array{rect[0], rect[1], rect[2], rect[3]};
        }

        return;
    }

    if (rect == nullptr) {
        openrac_frame_scissor(nullptr);
        return;
    }

    // In the game's own screen (Up Your Arsenal's 2D after the picture's copy is 512 x 512): the
    // recorder takes its size and the rectangle as they are.
    float width = 512.0f;
    float height = 448.0f;

    openrac_ui_screen(&width, &height);
    openrac_frame_screen(width, height);
    openrac_frame_scissor(rect);
}

void openrac_ui_place_begin(int side) {
    if (g_place_depth++ == 0) {
        g_side = static_cast<float>(side);
        g_place = g_place + 1 != 0 ? g_place + 1 : 1;
    }
}

void openrac_ui_place_end(void) {
    if (g_place_depth > 0 && --g_place_depth == 0) {
        g_side = 0.0f;
    }
}

void openrac_ui_line_begin(void) {
    if (g_line_depth++ == 0) {
        g_line = g_line + 1 != 0 ? g_line + 1 : 1;
    }
}

void openrac_ui_line_end(void) {
    if (g_line_depth > 0) {
        --g_line_depth;
    }
}

void openrac_ui_place_hold(int held) {
    g_place_held = held != 0;
}

void openrac_ui_place_hold_across(int held) {
    g_place_across_held = held != 0;
}

void openrac_ui_view(const openrac_ui_split_view* view) {
    g_view_cut.reset();

    // Outside a view the recorder's scissor counts again, from none.
    if (g_view || view != nullptr) {
        openrac_frame_scissor(nullptr);
    }

    // Kept as it is now: the caller's may go.
    if (view != nullptr) {
        g_view = *view;
    } else {
        g_view.reset();
    }
}

int openrac_ui_image(int table, int index, openrac_game_ui_image* out) {
    if (g_adapter == nullptr || g_adapter->image == nullptr) {
        return 0;
    }

    return g_adapter->image(table, index, out);
}

}  // extern "C"
