// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The native 2D core must preserve item data and placement without a renderer or game process.

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

#include "openrac/frame.h"
#include "openrac/ui.h"
#include "tests/check.h"

namespace {

// What the recorder stand-in saw of the core's calls across its C boundary.
struct Recorder {
    // The items, exactly as the core handed them across.
    std::vector<openrac_game_ui_item> items;
    // What the stand-in returns for each item: 1 takes it, 0 leaves it to the caller.
    int record_result = 1;
    // True when the last scissor the core handed across was null (the whole target).
    bool full_scissor = false;
    // The last clip rectangle the core handed across, as x0, y0, x1 and y1.
    std::array<float, 4> scissor{};
    // The P2 coordinate contract must be stamped before a non-null scissor reaches the recorder.
    std::array<float, 2> screen{};
};

// The recorder the C entry points below write and the tests read; only the test's thread uses it.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): C callbacks have no context.
Recorder g_recorder;

// Documented fallback screen dimensions do not depend on an installed game adapter.
constexpr float kDefaultWidth = 512.0f;
constexpr float kDefaultHeight = 448.0f;

// The synthetic adapter can leave its dimensions invalid while a program is loading.
void invalid_screen(float* width, float* height) {
    *width = 0.0f;
    *height = std::numeric_limits<float>::quiet_NaN();
}

// A large adapter screen proves the item carries its own units, rather than a scaled rectangle.
void wide_screen(float* width, float* height) {
    *width = 1024.0f;
    *height = 768.0f;
}

// A flat synthetic quad avoids all image decoding and GPU state in these core tests.
openrac_ui_quad flat_quad() {
    openrac_ui_quad quad{};

    quad.flags = OPENRAC_UI_FLAT;
    return quad;
}

// The core's documented fallback is usable before any game registers an adapter.
void test_default_screen() {
    openrac_ui_set_adapter(nullptr);
    float width = 0.0f;
    float height = 0.0f;

    openrac_ui_screen(&width, &height);
    CHECK(width == kDefaultWidth);
    CHECK(height == kDefaultHeight);
}

// Invalid adapter dimensions cannot reach scissor scaling or become non-finite item data.
void test_invalid_adapter_screen() {
    const openrac_ui_adapter adapter{invalid_screen, nullptr, nullptr};

    openrac_ui_set_adapter(&adapter);
    float width = 1.0f;
    float height = 1.0f;

    openrac_ui_screen(&width, &height);
    CHECK(width == kDefaultWidth);
    CHECK(height == kDefaultHeight);
    const openrac_ui_quad quad = flat_quad();

    CHECK(openrac_ui_draw_quad(&quad) == 1);
    CHECK(std::isfinite(g_recorder.items.back().screen_width));
    CHECK(std::isfinite(g_recorder.items.back().screen_height));
    openrac_ui_set_adapter(nullptr);
}

// Texture wrapping and per-corner colour are native item fields, not graphics-register words.
void test_quad_flags_and_screen() {
    const openrac_ui_adapter adapter{wide_screen, nullptr, nullptr};

    openrac_ui_set_adapter(&adapter);
    openrac_ui_quad quad{};

    quad.flags = OPENRAC_UI_SHADED | OPENRAC_UI_REPEAT | OPENRAC_UI_NEAREST;
    quad.image.pixels = 1;
    quad.image.width = 1;
    quad.image.height = 1;
    quad.rgba[0] = 0x80402010u;
    CHECK(openrac_ui_draw_quad(&quad) == 1);
    const openrac_game_ui_item& item = g_recorder.items.back();

    CHECK(item.flags == quad.flags);
    CHECK(item.image.pixels == quad.image.pixels);
    CHECK(item.rgba[0] == quad.rgba[0]);
    CHECK(item.screen_width == 1024.0f && item.screen_height == 768.0f);
    openrac_ui_set_adapter(nullptr);
}

// An absent image makes a rectangle flat and leaves no stale texture descriptor in the item.
void test_rect_without_image_is_flat() {
    const float rect[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    const std::uint32_t colours[4] = {1, 1, 1, 1};

    CHECK(openrac_ui_draw_rect(nullptr, rect, nullptr, colours, OPENRAC_UI_REPEAT) == 1);
    const openrac_game_ui_item& item = g_recorder.items.back();

    CHECK((item.flags & OPENRAC_UI_FLAT) != 0);
    CHECK((item.flags & OPENRAC_UI_REPEAT) != 0);
    CHECK(item.image.pixels == 0);
    CHECK(item.x[0] == rect[0] && item.x[1] == rect[2]);
}

// Nested placement belongs to the outer HUD element and ends only with its matching outer end.
void test_nested_placement() {
    const openrac_ui_quad quad = flat_quad();

    openrac_ui_place_begin(24);  // A synthetic HUD side shift in adapter pixels.
    CHECK(openrac_ui_draw_quad(&quad) == 1);
    const std::uint32_t outer = g_recorder.items.back().place;

    CHECK(outer != 0);
    CHECK(g_recorder.items.back().side == 24.0f);
    openrac_ui_place_begin(48);  // The nested shift must not replace its outer placement.
    CHECK(openrac_ui_draw_quad(&quad) == 1);
    CHECK(g_recorder.items.back().place == outer);
    CHECK(g_recorder.items.back().side == 24.0f);
    openrac_ui_place_end();
    CHECK(openrac_ui_draw_quad(&quad) == 1);
    CHECK(g_recorder.items.back().place == outer);
    openrac_ui_place_end();
    CHECK(openrac_ui_draw_quad(&quad) == 1);
    CHECK(g_recorder.items.back().place == 0 && g_recorder.items.back().side == 0.0f);
    openrac_ui_place_end();  // An unmatched end cannot create a negative nesting depth.
    openrac_ui_place_begin(24);
    CHECK(openrac_ui_draw_quad(&quad) == 1);
    CHECK(g_recorder.items.back().place != 0 && g_recorder.items.back().place != outer);
    openrac_ui_place_end();
}

// The words of one line carry its number; the next line has another, and a box has none.
void test_lines_of_text() {
    const openrac_ui_quad quad = flat_quad();
    const auto line = [&] {
        CHECK(openrac_ui_draw_quad(&quad) == 1);
        return g_recorder.items.back().line;
    };

    CHECK(line() == 0);
    openrac_ui_line_begin();
    const std::uint32_t first = line();

    CHECK(first != 0);
    openrac_ui_line_begin();
    CHECK(line() == first);
    openrac_ui_line_end();
    CHECK(line() == first);
    openrac_ui_line_end();
    CHECK(line() == 0);
    openrac_ui_line_end();  // An unmatched end does not count.
    openrac_ui_line_begin();
    CHECK(line() != 0 && line() != first);
    openrac_ui_line_end();
}

// A held part of a placement stays where it is, and the placement goes on after it.
void test_held_placement() {
    const openrac_ui_quad quad = flat_quad();

    openrac_ui_place_begin(24);
    CHECK(openrac_ui_draw_quad(&quad) == 1);
    const std::uint32_t outer = g_recorder.items.back().place;

    openrac_ui_place_hold(1);
    CHECK(openrac_ui_draw_quad(&quad) == 1);
    CHECK(g_recorder.items.back().place == 0 && g_recorder.items.back().side == 0.0f);
    openrac_ui_place_hold(0);
    CHECK(openrac_ui_draw_quad(&quad) == 1);
    CHECK(g_recorder.items.back().place == outer && g_recorder.items.back().side == 24.0f);
    openrac_ui_place_end();
}

// A renderer refusing a native item remains visible to the caller's transition policy.
void test_recorder_failure_is_returned() {
    const openrac_ui_quad quad = flat_quad();

    g_recorder.record_result = 0;
    CHECK(openrac_ui_draw_quad(&quad) == 0);
    g_recorder.record_result = 1;
}

// Removing a scissor forwards a full-target request rather than a stale rectangle.
void test_full_scissor() {
    openrac_ui_scissor(nullptr);
    CHECK(g_recorder.full_scissor);
}

// A scissor uses the guarded adapter dimensions and keeps its unscaled coordinates.
void test_scissor_screen() {
    const openrac_ui_adapter adapter{invalid_screen, nullptr, nullptr};

    openrac_ui_set_adapter(&adapter);
    const float rect[]{1.0f, 1.0f, 2.0f, 2.0f};  // Synthetic exclusive clip bounds.

    openrac_ui_scissor(rect);
    CHECK(g_recorder.screen[0] == kDefaultWidth && g_recorder.screen[1] == kDefaultHeight);
    CHECK(!g_recorder.full_scissor);
    CHECK(g_recorder.scissor[0] == rect[0] && g_recorder.scissor[2] == rect[2]);
    openrac_ui_set_adapter(nullptr);
}

// What is drawn in a split-screen view goes to the view's place at its scale, with its scissor, and
// out towards the view's edges with a placement; a cover of the canvas covers the view.
void test_split_view() {
    // The left view of a picture wider than the screen: a canvas of 340 by 224 at half size.
    const openrac_ui_split_view view{
        {-100.0f, 0.0f, 256.0f, 448.0f}, {-92.0f, 112.0f, 248.0f, 336.0f}, 0.5f, 93.0f, 168.0f
    };
    openrac_ui_quad quad = flat_quad();

    // One corner 40 pixels right of the canvas's middle, which is (78, 224), and 20 under it.
    const auto put = [&](float x0, float y0, float x1, float y1) {
        quad.x[0] = quad.x[2] = x0;
        quad.x[1] = quad.x[3] = x1;
        quad.y[0] = quad.y[1] = y0;
        quad.y[2] = quad.y[3] = y1;
        CHECK(openrac_ui_draw_quad(&quad) == 1);
        return g_recorder.items.back();
    };

    openrac_ui_view(&view);
    CHECK(g_recorder.full_scissor);
    openrac_game_ui_item item = put(118.0f, 244.0f, 128.0f, 254.0f);

    CHECK((item.flags & OPENRAC_UI_VIEW) != 0 && (item.flags & OPENRAC_UI_CLIP) == 0);
    CHECK(item.x[0] == 98.0f && item.y[0] == 234.0f && item.x[1] == 103.0f);
    CHECK(item.view[0] == view.rect[0] && item.view[3] == view.rect[3]);
    CHECK(item.place == 0 && item.side == 0.0f && item.down == 0.0f);

    // The scissor is the item's, scaled with it, and the recorder's stays off.
    const float cut[4] = {118.0f, 244.0f, 120.0f, 246.0f};

    openrac_ui_scissor(cut);
    CHECK(g_recorder.full_scissor);
    item = put(118.0f, 244.0f, 128.0f, 254.0f);
    CHECK((item.flags & OPENRAC_UI_CLIP) != 0 && item.clip[0] == 98.0f && item.clip[3] == 235.0f);
    openrac_ui_scissor(nullptr);

    // A cover, half a pixel short as the games' are.
    item = put(-92.5f, 111.5f, 247.5f, 335.5f);
    CHECK(item.x[0] == -100.0f && item.x[3] == 256.0f && item.y[0] == 0.0f && item.y[3] == 448.0f);

    // A placement goes out by the view's own way, held across only down, held not at all.
    openrac_ui_place_begin(0);
    item = put(-92.0f, 112.0f, -82.0f, 122.0f);
    CHECK(item.place != 0 && item.side == 93.0f && item.down == 168.0f);
    openrac_ui_place_hold_across(1);
    const std::uint32_t place = item.place;

    item = put(-92.0f, 112.0f, -82.0f, 122.0f);
    CHECK(item.place != 0 && item.place != place && item.side == 0.0f && item.down == 168.0f);
    openrac_ui_place_hold_across(0);
    openrac_ui_place_hold(1);
    item = put(-92.0f, 112.0f, -82.0f, 122.0f);
    CHECK(item.place == 0 && item.side == 0.0f && item.down == 0.0f);
    openrac_ui_place_hold(0);
    openrac_ui_place_end();

    // The whole screen again.
    openrac_ui_view(nullptr);
    item = put(118.0f, 244.0f, 128.0f, 254.0f);
    CHECK((item.flags & OPENRAC_UI_VIEW) == 0 && item.x[0] == 118.0f);
}

}  // namespace

// The recorder's C entry points the core calls, standing in for the frontend's.
extern "C" {

// Screen dimensions are recorder state, not a rewrite of the following clip rectangle.
void openrac_frame_screen(float width, float height) {
    g_recorder.screen = {width, height};
}

// Capture the C contract without starting a renderer, window or game.
int openrac_frame_ui_item(const openrac_game_ui_item* item) {
    g_recorder.items.push_back(*item);
    return g_recorder.record_result;
}

// A null scissor is distinct from any zero-sized clipping rectangle.
void openrac_frame_scissor(const float* rect) {
    g_recorder.full_scissor = rect == nullptr;

    // A null scissor leaves the last rectangle as it was.
    if (rect != nullptr) {
        // The rectangle is four floats.
        for (std::size_t i = 0; i < g_recorder.scissor.size(); ++i) {
            g_recorder.scissor[i] = rect[i];
        }
    }
}

}  // extern "C"

// Every case operates only on synthetic item data and the production 2D core.
int main() {
    test_default_screen();
    test_invalid_adapter_screen();
    test_quad_flags_and_screen();
    test_rect_without_image_is_flat();
    test_nested_placement();
    test_held_placement();
    test_lines_of_text();
    test_recorder_failure_is_returned();
    test_full_scissor();
    test_scissor_screen();
    test_split_view();

    return openrac::test::result();
}
