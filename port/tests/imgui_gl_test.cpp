// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Dear ImGui drawn with the renderer's own GL (renderer/ui/imgui_gl.h), as the Vulkan renderer's
// window draws the debug overlay and the Android drawer: a window's filled background lands where
// ImGui put it, in its colour, and nothing outside it. Run on OpenGL, ES (imgui_gl_es) and, under
// OPENRAC_GL_API=vulkan, the Vulkan renderer. Skipped (exit 77) where no context can be made.
// Expected pixels are the colours the test draws with, and for the blur its own arithmetic.

#include <cstdio>
#include <imgui.h>
#include <string>

#include "check.h"
#include "renderer/frame/colour_transfer.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/gl/gl.h"
#include "renderer/ui/backdrop_blur.h"
#include "renderer/ui/imgui_gl.h"
#include "renderer/ui/picture_bars.h"
#include "renderer_gl_context.h"

namespace {

using namespace openrac;
using namespace openrac::gl;

// The window's size in pixels, small enough for any test context.
constexpr int kWidth = 320;
constexpr int kHeight = 180;

// The pixel at (x, y) counted from the top, as ImGui counts.
void pixel(int x, int y, unsigned char rgba[4]) {
    glReadPixels(x, kHeight - 1 - y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
}

// A constant-colour background is desaturated equally in a fresh blur and an eased second blur.
void test_backdrop_blur() {
    constexpr int kRows = kHeight / 2;
    constexpr float kSigma = 8.0f;

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    // A primary colour has the same stored values in linear and sRGB window buffers.
    glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    renderer::ui::backdrop_blur::blur(kWidth, kHeight, kRows, kSigma);
    const auto blurred = renderer::ui::backdrop_blur::blur(kWidth, kHeight, kRows, kSigma);

    CHECK(blurred.texture != 0);
    CHECK(blurred.rows == kRows);

    GLuint read = 0;

    glGenFramebuffers(1, &read);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
    glFramebufferTexture2D(
        GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, blurred.texture, 0
    );
    unsigned char rgba[4] = {};

    glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    // The last Gaussian mixes in 20 percent luminance (0.072), giving about (4, 4, 208).
    CHECK(
        rgba[0] >= 2 && rgba[0] <= 6 && rgba[1] >= 2 && rgba[1] <= 6 && rgba[2] >= 206
        && rgba[2] <= 210
    );
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &read);
    renderer::ui::backdrop_blur::release();
}

// Returns whether the rectangle is the one given.
bool rect_is(const renderer::ui::picture_bars::Rect& r, int x, int y, int width, int height) {
    return r.x == x && r.y == y && r.width == width && r.height == height;
}

// The bars around a box: where each is, and the part of a 200 x 100 picture it shows.
void test_bars_around_a_box() {
    using renderer::ui::picture_bars::around;

    CHECK(around({0, 0, 1920, 1080}, 1920, 1080, 200, 100).count == 0);

    // 4:3 in 16:9: 240 of 1920 pixels a side are an eighth of the covering picture.
    const auto pillars = around({240, 0, 1440, 1080}, 1920, 1080, 200, 100);

    CHECK(pillars.count == 2);
    CHECK(rect_is(pillars.bars[0].to, 0, 0, 240, 1080));
    CHECK(rect_is(pillars.bars[1].to, 1680, 0, 240, 1080));
    CHECK(pillars.bars[0].from.x == 0 && pillars.bars[0].from.width == 25);
    CHECK(pillars.bars[1].from.x == 175 && pillars.bars[1].from.width == 25);
    // The covering picture is a third taller than the window: an eighth is cut at each end.
    CHECK(pillars.bars[0].from.y == 13 && pillars.bars[0].from.height == 75);

    // A box with room on every side has four bars, which do not overlap.
    const auto all = around({100, 50, 800, 500}, 1000, 600, 200, 100);

    CHECK(all.count == 4);
    CHECK(rect_is(all.bars[2].to, 100, 0, 800, 50));
    CHECK(rect_is(all.bars[3].to, 100, 550, 800, 50));
}

// A blue picture in the window's middle: its bars are blue too, darker, and the picture itself is
// as it was.
void test_blurred_bars() {
    namespace bars = renderer::ui::picture_bars;
    renderer::FrameBuffer picture;
    std::string error;

    CHECK(picture.create(kWidth / 2, kHeight, error));
    glBindFramebuffer(GL_FRAMEBUFFER, picture.id());
    glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    const bars::Shown shown{
        picture.id(),
        kWidth / 2,
        kHeight,
        kWidth,
        kHeight,
        {kWidth / 4, 0, kWidth / 2, kHeight},
        false
    };

    bars::prepare(shown);
    renderer::blit_colour(
        "test picture",
        picture.id(),
        0,
        {{0, 0},
         {kWidth / 2, kHeight},
         {kWidth / 4, 0},
         {kWidth * 3 / 4, kHeight},
         true,
         std::array{0.0f, 0.0f, 0.0f, 1.0f}}
    );
    bars::draw(shown);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    unsigned char rgba[4] = {};

    // The left bar, then the right one.
    for (const int x : {kWidth / 8, kWidth * 7 / 8}) {
        pixel(x, kHeight / 2, rgba);
        // Blue calmed to 208, 60 percent of it taken away.
        CHECK(rgba[0] <= 6 && rgba[1] <= 6 && rgba[2] >= 76 && rgba[2] <= 90);
    }

    pixel(kWidth / 2, kHeight / 2, rgba);
    CHECK(rgba[0] == 0 && rgba[1] == 0 && rgba[2] == 255);
    bars::release();
}

}  // namespace

int main() {
    test::GlContext context;
    std::string why;

    // A machine with no GL context cannot run this test, so it reports a skip.
    if (!context.open(why, kWidth, kHeight)) {
        std::printf("SKIP: no OpenGL context: %s\n", why.c_str());
        return test::kSkip;
    }

    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();

    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(kWidth, kHeight);
    std::string error;

    CHECK(renderer::ui::imgui_gl::init(error));

    // The reason init failed goes to stderr so a failing run says why.
    if (!error.empty()) {
        std::fprintf(stderr, "%s\n", error.c_str());
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(40.0f, 30.0f));
    ImGui::SetNextWindowSize(ImVec2(100.0f, 60.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(1.0f, 0.0f, 0.0f, 1.0f));
    ImGui::Begin("test", nullptr, ImGuiWindowFlags_NoDecoration);
    ImGui::TextUnformatted("OpenRAC");
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::Render();
    const auto draw_data = renderer::ui::imgui_gl::copy_draw_data(*ImGui::GetDrawData());

    // Building the next UI frame invalidates ImGui's original draw data, but not the render job's.
    ImGui::NewFrame();
    ImGui::Render();
    renderer::ui::imgui_gl::render(draw_data.get());

    unsigned char inside[4] = {};
    unsigned char outside[4] = {};

    pixel(130, 80, inside);  // in the window, clear of its text
    pixel(200, 120, outside);
    CHECK(inside[0] > 200 && inside[1] < 40 && inside[2] < 40);
    CHECK(outside[0] == 0 && outside[1] == 0 && outside[2] == 0);
    test_backdrop_blur();
    test_bars_around_a_box();
    test_blurred_bars();
    CHECK(glGetError() == GL_NO_ERROR);

    renderer::ui::imgui_gl::shutdown();
    ImGui::DestroyContext();

    return test::result();
}
