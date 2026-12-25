// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Private collision queries shared by floor sampling and enclosed-air propagation.

#pragma once
#include <algorithm>
#include <cmath>
#include <memory>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <utility>

#include "polaris/enhanced/lighting/embree_device.h"
#include "polaris/enhanced/lighting/interiors.h"

#include <embree4/rtcore.h>

namespace openrac::lighting::interiors::detail {
// ---- Collision queries ----

// Returns `a` minus `b`.
inline Point sub(Point a, Point b) {
    return {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
}

// Returns `a` plus `b`.
inline Point add(Point a, Point b) {
    return {a[0] + b[0], a[1] + b[1], a[2] + b[2]};
}

// Returns `a` scaled by `b`.
inline Point mul(Point a, float b) {
    return {a[0] * b, a[1] * b, a[2] * b};
}

// Returns the dot product of `a` and `b`.
inline float dot(Point a, Point b) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

// Returns the cross product of `a` and `b`.
inline Point cross(Point a, Point b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

// Returns the length of `a`.
inline float length(Point a) {
    return std::sqrt(dot(a, a));
}

// Owns collision acceleration; partially constructed scenes release every successful Embree allocation.
class Scene {
    std::vector<std::uint8_t> m_ignored_faces;  // Nonzero for faces that rays pass through.

    // Copies `triangles` into the vertex and index buffers of `geometry`.
    static void fill_buffers(RTCGeometry geometry, const std::vector<Triangle>& triangles) {
        auto* vertices = static_cast<Point*>(rtcSetNewGeometryBuffer(
            geometry,
            RTC_BUFFER_TYPE_VERTEX,
            0,
            RTC_FORMAT_FLOAT3,
            sizeof(Point),
            triangles.size() * 3
        ));
        auto* indices = static_cast<std::array<unsigned, 3>*>(rtcSetNewGeometryBuffer(
            geometry,
            RTC_BUFFER_TYPE_INDEX,
            0,
            RTC_FORMAT_UINT3,
            sizeof(std::array<unsigned, 3>),
            triangles.size()
        ));

        // Out-of-memory failures must not become writes through null buffer pointers.
        if (!vertices || !indices) {
            throw std::runtime_error("Embree collision buffer allocation failed");
        }

        // Copy each triangle.
        for (unsigned i = 0; i < triangles.size(); ++i) {
            // Each corner.
            for (unsigned k = 0; k < 3; ++k) {
                vertices[i * 3 + k] = triangles[i].vertices[k];
            }

            indices[i] = {i * 3, i * 3 + 1, i * 3 + 2};
        }
    }

    // Drops hits on the faces the geometry's user data marks as ignored.
    static void filter_ignored(const RTCFilterFunctionNArguments* args) {
        const auto* ignored = static_cast<const std::uint8_t*>(args->geometryUserPtr);

        // Each lane.
        for (unsigned lane = 0; lane < args->N; ++lane) {
            // Hits on ignored faces are dropped.
            if (args->valid[lane] && ignored[RTCHitN_primID(args->hit, args->N, lane)]) {
                args->valid[lane] = 0;
            }
        }
    }

public:
    // Embree device.
    std::unique_ptr<std::remove_pointer_t<RTCDevice>, decltype(&release_embree_device)> device{
        new_embree_device({}), release_embree_device
    };
    // Collision acceleration structure.
    std::unique_ptr<std::remove_pointer_t<RTCScene>, decltype(&rtcReleaseScene)> scene{
        nullptr, rtcReleaseScene
    };

    // Builds one immutable collision scene while local geometry remains independently owned.
    explicit Scene(const std::vector<Triangle>& triangles, std::vector<std::uint8_t> ignored = {})
        : m_ignored_faces(std::move(ignored)) {
        // The face mask must match the mesh.
        if (!m_ignored_faces.empty() && m_ignored_faces.size() != triangles.size()) {
            throw std::invalid_argument("collision face mask size does not match the mesh");
        }

        // Failed allocation leaves the remaining owners empty.
        if (!device) {
            throw std::runtime_error("Embree device unavailable");
        }

        scene.reset(rtcNewScene(device.get()));
        const std::unique_ptr<std::remove_pointer_t<RTCGeometry>, decltype(&rtcReleaseGeometry)>
            geometry{rtcNewGeometry(device.get(), RTC_GEOMETRY_TYPE_TRIANGLE), rtcReleaseGeometry};

        // Buffer setup requires both valid acceleration objects.
        if (!scene || !geometry) {
            throw std::runtime_error("Embree collision allocation failed");
        }

        // Floor columns often lie exactly on a triangle edge. Without this flag such a ray hits or
        // misses depending on the CPU's Embree kernels.
        rtcSetSceneFlags(scene.get(), RTC_SCENE_FLAG_ROBUST);
        fill_buffers(geometry.get(), triangles);

        // Ignored faces need the mask.
        if (!m_ignored_faces.empty()) {
            rtcSetGeometryUserData(geometry.get(), m_ignored_faces.data());
            rtcSetGeometryIntersectFilterFunction(geometry.get(), filter_ignored);
        }

        rtcCommitGeometry(geometry.get());
        rtcAttachGeometry(scene.get(), geometry.get());
        commit_embree_scene(scene.get());

        // The owners also release resources when Embree rejects the build.
        if (rtcGetDeviceError(device.get()) != RTC_ERROR_NONE) {
            throw std::runtime_error("Embree collision build failed");
        }
    }

    // Returns true when rays pass through face `index`.
    [[nodiscard]] bool ignores_face(unsigned index) const {
        return !m_ignored_faces.empty() && m_ignored_faces[index];
    }

    // Finds the nearest two-sided collision hit along a finite or unbounded ray.
    [[nodiscard]] RTCRayHit hit(Point p, Point d, float far, float near = 0.015f) const {
        RTCRayHit h{};

        h.ray.org_x = p[0];
        h.ray.org_y = p[1];
        h.ray.org_z = p[2];
        h.ray.dir_x = d[0];
        h.ray.dir_y = d[1];
        h.ray.dir_z = d[2];
        h.ray.tnear = near;
        h.ray.tfar = far;
        h.ray.mask = ~0u;
        h.hit.geomID = RTC_INVALID_GEOMETRY_ID;
        rtcIntersect1(scene.get(), &h);

        return h;
    }

    // Returns true when nothing solid lies between `a` and `b`.
    [[nodiscard]] bool clear(Point a, Point b) const {
        auto d = sub(b, a);
        const float distance = length(d);

        return distance < 0.02f
               || hit(a, mul(d, 1 / distance), distance).hit.geomID == RTC_INVALID_GEOMETRY_ID;
    }
};

// Tests a finite edge against the independent lighting-only acceleration structure.
inline bool crosses_lighting_barrier(const Scene* barriers, Point from, Point to) {
    // No barriers or no movement crosses nothing.
    if (!barriers || from == to) {
        return false;
    }

    // Include both endpoints so a barrier aligned with a voxel centre cannot be crossed.
    return barriers->hit(from, sub(to, from), 1.0f, 0.0f).hit.geomID != RTC_INVALID_GEOMETRY_ID;
}

// Attach authored endpoint evidence, then propagate through enclosed air.
void assign_transition_labels(
    const Scene& scene,
    std::span<const Transition> transitions,
    const Settings& settings,
    const Scene* barriers,
    Result& result
);
}  // namespace openrac::lighting::interiors::detail
