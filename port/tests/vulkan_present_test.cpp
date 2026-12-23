// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests the Vulkan backend's one copy to the screen (present-single-copy, docs/port/RENDER_PERF.md
// "R-07"): the frontend's present() clears the window black and blits the frame's picture into a
// box of it, and the backend then copies the window into the screen. With the entry on, that blit
// waits and the present makes one blit of the picture straight into the screen.
//
// A swapchain cannot be read back, so vkgl::test_present_paths draws the copy that waits into two
// stand-ins of the screen, once the single way and once the two-step way, and the test compares
// them byte for byte: the composed blit is the only new arithmetic. Then a draw into the window
// after the blit makes the copy at once, and the window reads back as it does with the entry off.
// The picture is four flat colours, so a blit's filtering shows wherever the paths differ.
//
// Skipped (77) where Vulkan cannot open.

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <future>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <volk.h>

#include "common/result.h"
#include "platform/pump.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/gl/gl.h"
#include "renderer/settings/render_opt.h"
#include "renderer/vulkan/graph/temporal_graph.h"
#include "renderer/vulkan/vkgl.h"
#include "tests/check.h"
#include "tests/renderer_gl_context.h"

namespace {

using namespace openrac::gl;
namespace render_opt = openrac::renderer::render_opt;

// NOLINTBEGIN(readability-function-size): the parameters are vkAcquireNextImageKHR's.

// Stands in for vkAcquireNextImageKHR with a failure no new swapchain can mend.
VKAPI_ATTR VkResult VKAPI_CALL
fail_acquire(VkDevice, VkSwapchainKHR, std::uint64_t, VkSemaphore, VkFence, std::uint32_t*) {
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

// Stands in for vkAcquireNextImageKHR with a lost surface, which a new swapchain mends.
VKAPI_ATTR VkResult VKAPI_CALL
lose_surface(VkDevice, VkSwapchainKHR, std::uint64_t, VkSemaphore, VkFence, std::uint32_t*) {
    return VK_ERROR_SURFACE_LOST_KHR;
}

// NOLINTEND(readability-function-size)

// Runs `work` on another thread while this one pumps the window's events, until it ends.
void work_on_worker(std::function<void()> work) {
    auto submitted = std::async(std::launch::async, std::move(work));

    // The window needs its events pumped while the worker waits on the surface.
    while (submitted.wait_for(std::chrono::milliseconds(10)) == std::future_status::timeout) {
        openrac::platform::pump_events();
    }

    submitted.get();
}

// Swaps `window` at its drawable size from another thread, as the game's render thread does.
void swap_on_worker(openrac::platform::Window& window) {
    int width = 0;
    int height = 0;

    window.drawable_size(width, height);
    CHECK(width > 0 && height > 0);
    work_on_worker([&] { window.swap(width, height); });
}

// Checks that a lost surface is renewed and the next swap still copies to the screen.
void test_surface_renewal(openrac::platform::Window& window) {
    const auto acquire = vkAcquireNextImageKHR;

    vkAcquireNextImageKHR = lose_surface;

    // Put the real acquire back before the failure goes on, so later tests see a working driver.
    try {
        swap_on_worker(window);
    } catch (...) {
        vkAcquireNextImageKHR = acquire;
        throw;
    }

    vkAcquireNextImageKHR = acquire;
    const auto before = openrac::vkgl::submission_counters().fullscreen_copies;

    swap_on_worker(window);
    CHECK(openrac::vkgl::submission_counters().fullscreen_copies > before);
}

// An acquire failure must reach the caller without submitting the frame offscreen.
void test_fatal_acquire() {
    const auto acquire = vkAcquireNextImageKHR;

    vkAcquireNextImageKHR = fail_acquire;
    const auto before = openrac::vkgl::submission_counters().submits;
    bool rejected = false;

    // The acquire failure has to reach the caller as a recording failure naming the acquire.
    try {
        openrac::vkgl::present();
    } catch (const openrac::vkgl::RecordingFailure& failure) {
        rejected = std::string_view(failure.what()).find("acquire swapchain image")
                   != std::string_view::npos;
    } catch (...) {
        vkAcquireNextImageKHR = acquire;
        throw;
    }

    vkAcquireNextImageKHR = acquire;
    CHECK(rejected);
    CHECK(openrac::vkgl::submission_counters().submits == before);
}

// The window (the default framebuffer) and the picture, of other sizes so the blit scales.
constexpr int kWindowWidth = 64;
constexpr int kWindowHeight = 48;
constexpr int kPictureWidth = 40;
constexpr int kPictureHeight = 24;

// Where the frontend's box goes: inset from the window, as a letterboxed picture is.
constexpr int kBoxLeft = 6;
constexpr int kBoxBottom = 9;
constexpr int kBoxRight = 58;
constexpr int kBoxTop = 39;

// A picture: a framebuffer object with an RGBA8 texture.
struct Picture {
    GLuint texture = 0;      // The colour texture.
    GLuint framebuffer = 0;  // The framebuffer that draws into it.
};

// Makes the picture and paints it four flat colours, a quarter each, red at the bottom left.
Picture make_picture() {
    Picture p;

    glGenTextures(1, &p.texture);
    glBindTexture(GL_TEXTURE_2D, p.texture);
    glTexImage2D(
        GL_TEXTURE_2D,
        0,
        GL_RGBA8,
        kPictureWidth,
        kPictureHeight,
        0,
        GL_RGBA,
        GL_UNSIGNED_BYTE,
        nullptr
    );
    glGenFramebuffers(1, &p.framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, p.framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, p.texture, 0);
    glViewport(0, 0, kPictureWidth, kPictureHeight);
    // One colour per quarter: x then y, in the order of a reading from the bottom left.
    constexpr std::array<std::array<float, 4>, 4> kQuarters = {{
        {1.0f, 0.0f, 0.0f, 1.0f},
        {0.0f, 1.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, 1.0f, 1.0f},
        {1.0f, 1.0f, 1.0f, 1.0f},
    }};
    glEnable(GL_SCISSOR_TEST);

    // Each quarter cleared to its colour inside its scissor box.
    for (std::size_t n = 0; n < kQuarters.size(); ++n) {
        const int x = static_cast<int>(n % 2) * kPictureWidth / 2;
        const int y = static_cast<int>(n / 2) * kPictureHeight / 2;

        glScissor(x, y, kPictureWidth / 2, kPictureHeight / 2);
        glClearColor(kQuarters[n][0], kQuarters[n][1], kQuarters[n][2], kQuarters[n][3]);
        glClear(GL_COLOR_BUFFER_BIT);
    }

    glDisable(GL_SCISSOR_TEST);

    return p;
}

// Does what the frontend's present() does: the window cleared black, the picture blitted into
// the box, its first row at the top when `flip`, with `filter`.
void blit_to_window(const Picture& p, bool flip, GLenum filter) {
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, p.framebuffer);
    const int y0 = flip ? kBoxTop : kBoxBottom;
    const int y1 = flip ? kBoxBottom : kBoxTop;

    glBlitFramebuffer(
        0,
        0,
        kPictureWidth,
        kPictureHeight,
        kBoxLeft,
        y0,
        kBoxRight,
        y1,
        GL_COLOR_BUFFER_BIT,
        filter
    );
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
}

// Returns whether `pixels` holds a texel that is not black: the picture arrived.
bool shows_picture(const std::vector<std::uint8_t>& pixels) {
    // Any colour channel of any texel (four bytes a texel; the fourth is alpha).
    for (std::size_t n = 0; n < pixels.size(); ++n) {
        // Alpha is 255 everywhere, black included.
        if (n % 4 != 3 && pixels[n] != 0) {
            return true;
        }
    }

    return false;
}

// Tests that the one blit into the screen gives the bytes the two copies give, for a blit
// `flip`ped or not, with `filter`.
void test_one_copy_is_the_two_copies(const Picture& p, bool flip, GLenum filter) {
    blit_to_window(p, flip, filter);
    std::vector<std::uint8_t> single;
    std::vector<std::uint8_t> two_step;

    CHECK(openrac::vkgl::test_present_paths(single, two_step));
    CHECK(!single.empty() && single.size() == two_step.size());
    CHECK(single == two_step);
    CHECK(shows_picture(single));
}

// Copies the whole of `bars` into the window beside the picture's box, left and right, as the
// frontend fills blurred bars after the picture.
void blit_bars(const Picture& bars) {
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, bars.framebuffer);

    // The left bar, then the right one: their first and last columns in the window.
    for (const auto& [x0, x1] : {std::pair{0, kBoxLeft}, std::pair{kBoxRight, kWindowWidth}}) {
        glBlitFramebuffer(
            0,
            0,
            kPictureWidth,
            kPictureHeight,
            x0,
            0,
            x1,
            kWindowHeight,
            GL_COLOR_BUFFER_BIT,
            GL_LINEAR
        );
    }

    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
}

// Tests that bars copied beside the picture wait with it, and that the screen then gets the bytes
// the copies through the window give.
void test_bars_wait_with_the_picture(const Picture& p, const Picture& bars) {
    std::vector<std::uint8_t> plain;
    std::vector<std::uint8_t> single;
    std::vector<std::uint8_t> two_step;

    blit_to_window(p, false, GL_LINEAR);
    CHECK(openrac::vkgl::test_present_paths(plain, two_step));
    blit_to_window(p, false, GL_LINEAR);
    blit_bars(bars);
    CHECK(openrac::vkgl::test_present_paths(single, two_step));
    CHECK(!single.empty() && single == two_step);
    // The bars are in it: without them the window is black there.
    CHECK(single != plain);
}

// Draws the picture into the window as the frontend does, then a square over it (a stand-in for
// an overlay drawn after the present's blit), and returns the window read back.
std::vector<std::uint8_t> window_with_overlay(const Picture& p) {
    blit_to_window(p, true, GL_LINEAR);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glEnable(GL_SCISSOR_TEST);
    // The overlay: a square across the box's edge, so it covers both picture and border.
    glScissor(2, 2, 16, 16);
    glClearColor(1.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(kWindowWidth * kWindowHeight * 4));

    glReadPixels(0, 0, kWindowWidth, kWindowHeight, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());

    return pixels;
}

// Tests that a draw into the window after the blit makes the copy first: the window reads back
// as it does with present-single-copy off, and no copy waits any more.
void test_a_draw_after_the_blit_makes_the_copy(const Picture& p) {
    const std::vector<std::uint8_t> on = window_with_overlay(p);
    std::vector<std::uint8_t> unused;

    CHECK(!openrac::vkgl::test_present_paths(unused, unused));
    render_opt::set(render_opt::Opt::PresentSingleCopy, false);
    const std::vector<std::uint8_t> off = window_with_overlay(p);

    render_opt::set(render_opt::Opt::PresentSingleCopy, true);
    CHECK(on == off);
    CHECK(shows_picture(on));
}

// Returns the full-screen copies one frame of the frontend's present makes: the blit into the
// window, then the window shown (the copy to the screen where the window has a swapchain).
std::uint64_t copies_of_a_frame(openrac::test::GlContext& context, const Picture& p) {
    const std::uint64_t before = openrac::vkgl::submission_counters().fullscreen_copies;

    blit_to_window(p, true, GL_LINEAR);
    context.window().swap();
    return openrac::vkgl::submission_counters().fullscreen_copies - before;
}

// Tests that a frame shown with present-single-copy makes no more full-screen copies than without,
// and prints both counts for the report (one fewer where the window has a swapchain).
void test_a_frame_copies_less(openrac::test::GlContext& context, const Picture& p) {
    const std::uint64_t on = copies_of_a_frame(context, p);

    render_opt::set(render_opt::Opt::PresentSingleCopy, false);
    const std::uint64_t off = copies_of_a_frame(context, p);

    render_opt::set(render_opt::Opt::PresentSingleCopy, true);
    std::printf(
        "vk_fullscreen_copies a frame: %llu on, %llu off\n",
        static_cast<unsigned long long>(on),
        static_cast<unsigned long long>(off)
    );
    CHECK(on <= off);
}

// Copies the window into `copy` through a temporal blit that reads it as a shader would; an
// error when the blit could not be recorded.
openrac::Result<void> read_deferred_window(const openrac::renderer::FrameBuffer& copy) {
    // The synchronous callback reads the physical default image only after its pending copy is
    // complete.
    return openrac::vkgl::temporal_blit(
        "read deferred window", 0, copy.id(), openrac::vkgl::TemporalConsumer::Shader, [&] {
            glBlitFramebuffer(
                0,
                0,
                kWindowWidth,
                kWindowHeight,
                0,
                0,
                kWindowWidth,
                kWindowHeight,
                GL_COLOR_BUFFER_BIT,
                GL_NEAREST
            );
        }
    );
}

// A postprocess reading deferred window colour must materialize it before a preserved graph import.
void test_temporal_read_after_deferred_copy(const Picture& picture) {
    namespace vkgl = openrac::vkgl;
    openrac::renderer::FrameBuffer copy;
    std::string error;

    CHECK(copy.create(kWindowWidth, kWindowHeight, error));
    std::vector<std::uint8_t> reference;

    // Each recording queues complete window composition, then explicitly reads that colour.
    for (const bool repeated : {false, true}) {
        const auto queued = vkgl::temporal_blit(
            "deferred temporal presentation",
            picture.framebuffer,
            0,
            vkgl::TemporalConsumer::Attachment,
            [&] { blit_to_window(picture, true, GL_LINEAR); }
        );
        CHECK(queued);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, copy.id());
        CHECK(read_deferred_window(copy));
        const auto pixels = copy.read_rgba();

        // The first recording sets the picture the second has to match.
        if (!repeated) {
            reference = pixels;
            continue;
        }

        CHECK(reference == pixels);
    }
}

// Checks both submission paths against a real surface, then a lost surface and a fatal acquire;
// returns the test's result, which ends the run.
int test_swapchain(openrac::test::GlContext& context, const Picture& picture) {
    const Picture bars = make_picture();

    // Exercise both submission paths against images acquired from a real surface.
    for (const bool tight : {true, false}) {
        render_opt::set(render_opt::Opt::VkTightSync, tight);
        const auto before = openrac::vkgl::submission_counters().fullscreen_copies;

        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glClearColor(0.25f, 0.5f, 0.75f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);

        // The tight sync path swaps from a worker; the other from this thread.
        if (tight) {
            swap_on_worker(context.window());
        } else {
            context.window().swap();
        }

        CHECK(openrac::vkgl::submission_counters().fullscreen_copies > before);

        // The picture with bars beside it, a few frames in a row so the bars' picture is reused.
        for (int frame = 0; frame < 4; ++frame) {
            blit_to_window(picture, false, GL_LINEAR);
            blit_bars(bars);
            context.window().swap();
        }
    }

    test_surface_renewal(context.window());
    CHECK(openrac::vkgl::submission_counters().validation_errors == 0);
    test_fatal_acquire();
    work_on_worker([&] { context.window().close_vulkan(); });

    return openrac::test::result();
}

}  // namespace

int main(int argc, char** argv) {
    const bool swapchain = argc == 2 && std::string_view{argv[1]} == "--swapchain";
    const char* driver = std::getenv("SDL_VIDEO_DRIVER");

    // The swapchain run needs a real display; an offscreen driver has no surface to acquire from.
    if (swapchain
        && (!openrac::platform::Platform::display_available()
            || (driver && std::string_view{driver} == "offscreen"))) {
        std::puts("SKIP: a windowing display is required for swapchain acquisition");
        return openrac::test::kSkip;
    }

    openrac::test::GlContext context;
    std::string error;

    // No Vulkan here (or it fell back to OpenGL): nothing of the backend to test.
    if (!context.open(
            error, kWindowWidth, kWindowHeight, swapchain, swapchain ? work_on_worker : nullptr
        )
        || !openrac::vkgl::active()) {
        std::printf("SKIP: Vulkan unavailable: %s\n", error.c_str());
        return openrac::test::kSkip;
    }

    // Exercise the single-copy path, whatever OPENRAC_RENDER_OPT_OFF says.
    // Attachment discard always uses deferred passes when available.
    render_opt::set(render_opt::Opt::PresentSingleCopy, true);
    const Picture picture = make_picture();

    // With a real swapchain, the present paths are checked against it and the run ends there.
    if (swapchain) {
        return test_swapchain(context, picture);
    }

    // Stand-in screen images exercise graph transfer boundaries without a visible swapchain.
    {
        test_one_copy_is_the_two_copies(picture, true, GL_LINEAR);
        test_one_copy_is_the_two_copies(picture, false, GL_NEAREST);
        test_bars_wait_with_the_picture(picture, make_picture());
        test_a_draw_after_the_blit_makes_the_copy(picture);
        test_a_frame_copies_less(context, picture);
    }
    test_temporal_read_after_deferred_copy(picture);
    CHECK(openrac::vkgl::submission_counters().validation_errors == 0);

    return openrac::test::result();
}
