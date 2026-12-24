// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The configuration every Embree device of the offline baker is made with. Embree picks its ray
// kernels (SSE2, SSE4.2, AVX, AVX2, AVX-512) from the CPU it runs on, and their hits differ in the
// last bits, so a bake differs a little from one CPU to the next. OPENRAC_EMBREE_MAX_ISA caps the
// kernels for the tests that pin a bake's exact result; unset, Embree uses the CPU's best.
//
// Every device and every scene build goes through these functions. Embree's own thread pool is one
// for the whole program, as large as its largest device asks for, but a build keeps room only for
// the threads there are when it starts. A device made meanwhile, for another level, can add threads
// that join the build and write past that room.

#pragma once

#include <mutex>
#include <shared_mutex>
#include <string>

#include "common/env.h"

#include <embree4/rtcore.h>

namespace openrac::lighting {

// Held shared by each scene build, and alone by what can change the number of Embree's threads.
inline std::shared_mutex& embree_threads_mutex() {
    static std::shared_mutex mutex;
    return mutex;
}

// Makes an Embree device with `config` (Embree's own "name=value,..." text, which may be empty)
// and the OPENRAC_EMBREE_MAX_ISA cap when it is set. Null when Embree cannot make one.
[[nodiscard]] inline RTCDevice new_embree_device(std::string config) {
    // The cap joins the caller's settings.
    if (const auto isa = env::value(env::Var::EmbreeMaxIsa)) {
        config += (config.empty() ? "" : ",") + std::string("max_isa=") + std::string(*isa);
    }

    const std::unique_lock lock(embree_threads_mutex());

    return rtcNewDevice(config.empty() ? nullptr : config.c_str());
}

// Releases `device`; its scenes are released first.
inline void release_embree_device(RTCDevice device) {
    const std::unique_lock lock(embree_threads_mutex());

    rtcReleaseDevice(device);
}

// Builds `scene`. Other scenes can be built at the same time.
inline void commit_embree_scene(RTCScene scene) {
    const std::shared_lock lock(embree_threads_mutex());

    rtcCommitScene(scene);
}
}  // namespace openrac::lighting
