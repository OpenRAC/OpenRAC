// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Builds scenes while another thread makes and releases larger devices, as a bake of two levels
// does: Embree's thread count changes all the time, and no build may crash.

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <exception>

#include "common/joining_thread.h"
#include "polaris/enhanced/lighting/embree_device.h"
#include "tests/check.h"

namespace {
using namespace openrac::lighting;

constexpr unsigned kTriangles = 3000;  // Enough that a build has work for several threads.
constexpr unsigned kBuilds = 500;      // Without the lock, far fewer crashed.

// Builds one scene of `triangles` triangles on `device`.
void build(RTCDevice device, unsigned triangles) {
    RTCScene scene = rtcNewScene(device);
    RTCGeometry geometry = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_TRIANGLE);

    auto* vertices = static_cast<std::array<float, 3>*>(rtcSetNewGeometryBuffer(
        geometry,
        RTC_BUFFER_TYPE_VERTEX,
        0,
        RTC_FORMAT_FLOAT3,
        sizeof(std::array<float, 3>),
        std::size_t{triangles} * 3
    ));
    auto* indices = static_cast<unsigned*>(rtcSetNewGeometryBuffer(
        geometry,
        RTC_BUFFER_TYPE_INDEX,
        0,
        RTC_FORMAT_UINT3,
        sizeof(std::array<unsigned, 3>),
        triangles
    ));

    // Triangles spread over a small box; their exact places do not matter.
    for (unsigned i = 0; i < triangles * 3; ++i) {
        vertices[i] =
            {static_cast<float>(i * 7919 % 1000),
             static_cast<float>(i * 104'729 % 1000),
             static_cast<float>(i * 1'299'709 % 1000)};
        indices[i] = i;
    }

    rtcCommitGeometry(geometry);
    rtcAttachGeometry(scene, geometry);
    rtcReleaseGeometry(geometry);
    commit_embree_scene(scene);
    CHECK(rtcGetDeviceError(device) == RTC_ERROR_NONE);
    rtcReleaseScene(scene);
}

// Builds on a one-thread device while devices with every CPU thread come and go.
void test_builds_while_devices_change() {
    std::atomic<bool> stop{false};
    RTCDevice device = new_embree_device("threads=1");

    {
        const openrac::JoiningThread other([&stop] {
            // Another level's scenes, each with a device of its own.
            while (!stop) {
                RTCDevice larger = new_embree_device({});

                build(larger, 8);
                release_embree_device(larger);
            }
        });

        // This level's builds.
        for (unsigned i = 0; i < kBuilds; ++i) {
            build(device, kTriangles);
        }

        stop = true;
    }

    release_embree_device(device);
}
}  // namespace

int main() {
    // A failure is reported, not thrown.
    try {
        test_builds_while_devices_change();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return EXIT_FAILURE;
    }

    return openrac::test::result();
}
