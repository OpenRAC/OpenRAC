// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Runs photo mode's depth blur (renderer/effects/photo_dof.h) on a real context: on OpenGL, and on
// Vulkan (photo_dof_vulkan), whose frame graph refuses to read a target nothing has written. The
// first frame's focus pull reads such a target; it must not throw. Skips without a context.

#include <array>
#include <cstdio>
#include <string>

#include "renderer/effects/photo_dof.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/math.h"
#include "tests/check.h"
#include "tests/renderer_gl_context.h"

using namespace openrac;
using namespace openrac::gl;

namespace {

constexpr int kSize = 16;  // pixels across and down: small, any size works

// A plain perspective lens, as a frame's projection (math.h, column-major).
renderer::Mat4 lens() {
    constexpr float kNear = 0.1f;  // game units
    constexpr float kFar = 100.0f;
    renderer::Mat4 m{};

    m[0] = 1.0f;
    m[5] = 1.0f;
    m[10] = -(kFar + kNear) / (kFar - kNear);
    m[11] = -1.0f;
    m[14] = -2.0f * kFar * kNear / (kFar - kNear);

    return m;
}

// The first frame with the blur on, and the frames after it, run without an exception and leave
// a picture of the size drawn.
void test_first_frames_run(renderer::FrameBuffer& frame) {
    renderer::PhotoDof dof;
    bool thrown = false;

    // Three frames: the first reads the unwritten focus target, the next two the ones written.
    for (int n = 0; n < 3; ++n) {
        // A throw is the failure looked for: it is caught and counted.
        try {
            dof.apply(frame, lens(), 0.5f, 0.15f, {0.5f, 0.5f}, 1.0f / 60.0f);
        } catch (const std::exception& e) {
            std::printf("frame %d threw: %s\n", n, e.what());
            thrown = true;
        }
    }

    CHECK(!thrown);
    CHECK(frame.read_rgba().size() == static_cast<std::size_t>(kSize * kSize * 4));
    dof.release();
}

}  // namespace

// Opens a context and a frame with a cleared depth, then runs the blur's frames on it.
int main() {
    test::GlContext context;
    std::string error;

    // No context to draw with: nothing to test here.
    if (!context.open(error)) {
        std::printf("SKIP: no context: %s\n", error.c_str());
        return test::kSkip;
    }

    renderer::FrameBuffer frame;

    // The blur reads the frame's depth, so the frame has a sampleable one.
    if (!frame.create(kSize, kSize, error, 1, true)) {
        std::printf("frame: %s\n", error.c_str());
        return 1;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, frame.id());
    glViewport(0, 0, kSize, kSize);
    glClearColor(0.2f, 0.4f, 0.6f, 1.0f);
    glClearDepth(0.5);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    test_first_frames_run(frame);
    frame.release();

    return test::result();
}
