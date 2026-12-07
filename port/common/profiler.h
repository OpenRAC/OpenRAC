// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Optional Tracy instrumentation, independent of the in-game statistics frame owner. Built with
// OPENRAC_TRACY it times named zones and frames for the Tracy profiler; without it every call here
// is an empty inline that compiles away.
#pragma once

#include <chrono>
#include <cstdint>
#include <source_location>
#include <string_view>

#ifdef OPENRAC_TRACY
#include <tracy/Tracy.hpp>
#endif

namespace openrac::profiling {

// Explicit RGB zone colours keep blocked threads visually separate from active work.
enum class ZoneColour : std::uint32_t {
    Idle = 0x606870,  // Muted blue-grey for idle and synchronization waits.
};

// The graphics backend's calls that time a zone on the GPU too.
//
// Backend hooks are installed before rendering starts and removed after the worker stops.
struct GpuHooks {
    // Opens a GPU zone with the given name and place, and returns its handle for `end`.
    void* (*begin)(std::string_view, std::source_location) = nullptr;
    // Closes the GPU zone whose handle `begin` returned.
    void (*end)(void*) = nullptr;
};

#ifdef OPENRAC_TRACY
// A Tracy zone that times the scope it lives in, on the CPU and optionally on the GPU.
//
// Not copyable. A thread-local lifetime: never move a zone across the scene-snapshot handoff.
class Zone {
public:
    // Opens a CPU zone named `name` at `location`, which lasts until the zone is destroyed. With
    // `gpu`, it also opens a GPU zone through the installed hooks, when a capture is attached and
    // hooks are installed.
    explicit Zone(
        std::string_view name,
        bool gpu = false,
        std::source_location location = std::source_location::current()
    );
    // Marks CPU-only idle or wait time with an explicit colour; timing and ownership stay
    // unchanged.
    explicit Zone(
        std::string_view name,
        ZoneColour colour,
        std::source_location location = std::source_location::current()
    );
    // Closes the GPU zone, if one was opened; the CPU zone closes with `m_cpu`.
    ~Zone();
    Zone(const Zone&) = delete;
    Zone& operator=(const Zone&) = delete;

private:
    tracy::ScopedZone m_cpu;             // The CPU zone, open for the object's life.
    void* m_gpu = nullptr;               // The GPU zone's handle from the hooks; null when none.
    void (*m_gpu_end)(void*) = nullptr;  // The hook that closes `m_gpu`, kept from its opening.
};

// Returns whether a Tracy capture is attached.
bool connected();
// Waits at most the requested duration for a capture; offline tools may use it before loading.
// Returns whether a capture is attached at the end.
bool wait_for_connection(std::chrono::milliseconds timeout);
// Names the calling thread; name must remain valid until this call returns.
void thread_name(const char* name);
// Marks the end of a displayed frame, or of a frame of a named simulation/bake stream (static
// names only).
void frame(const char* name = nullptr);
// Registers the graphics owner's timestamp implementation, or clears it with nullptr. The hooks
// are kept by pointer, so they must outlive their registration.
void set_gpu_hooks(const GpuHooks* hooks);
#else
// A zone that does nothing, for builds without Tracy.
class Zone {
public:
    // Does nothing; keeps the call sites of the Tracy build.
    explicit Zone(
        std::string_view, bool = false, std::source_location = std::source_location::current()
    ) {}

    // Retains the same call sites when profiling is compiled out.
    explicit Zone(
        std::string_view, ZoneColour, std::source_location = std::source_location::current()
    ) {}

    ~Zone() = default;
    Zone(const Zone&) = delete;
    Zone& operator=(const Zone&) = delete;
};

// Returns false: there is no Tracy to attach to.
inline bool connected() {
    return false;
}

// Returns false at once, without waiting.
inline bool wait_for_connection(std::chrono::milliseconds) {
    return false;
}

// Does nothing without Tracy.
inline void thread_name(const char*) {}

// Does nothing without Tracy.
inline void frame(const char* = nullptr) {}

// Does nothing without Tracy.
inline void set_gpu_hooks(const GpuHooks*) {}
#endif

}  // namespace openrac::profiling
