// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The Tracy build of the profiler (profiler.h): the zones and the backend hooks. Ordinary builds
// do not link Tracy and compile nothing here.
#include "common/profiler.h"

#ifdef OPENRAC_TRACY
#include <atomic>
#include <cstring>
#include <thread>

namespace openrac::profiling {
namespace {
// The graphics backend's GPU hooks, or null. Atomic; set by the backend when it opens and closes,
// read by every thread that opens a zone.
std::atomic<const GpuHooks*> gpu_hooks = nullptr;
}  // namespace

Zone::Zone(std::string_view name, bool gpu, std::source_location location)
    : m_cpu(
          location.line(),
          location.file_name(),
          std::strlen(location.file_name()),
          location.function_name(),
          std::strlen(location.function_name()),
          name.data(),
          name.size(),
          0u
      ) {
    // Without an attached capture, no GPU zone is opened.
    if (!connected()) {
        return;
    }

    const auto* hooks = gpu_hooks.load();

    // Time on the GPU only when the caller asked and a backend has installed both hooks.
    if (gpu && hooks && hooks->begin && hooks->end) {
        m_gpu = hooks->begin(name, location);
        m_gpu_end = hooks->end;
    }
}

Zone::Zone(std::string_view name, ZoneColour colour, std::source_location location)
    : Zone(name, false, location) {
    m_cpu.Color(static_cast<std::uint32_t>(colour));
}

Zone::~Zone() {
    // Only a zone that opened a GPU zone has one to close.
    if (m_gpu) {
        m_gpu_end(m_gpu);
    }
}

bool connected() {
    return tracy::GetProfiler().IsConnected();
}

bool wait_for_connection(std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;

    // Poll for the capture until it attaches or the time runs out, every 10 ms.
    while (!connected() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    return connected();
}

void thread_name(const char* name) {
    tracy::SetThreadName(name);
}

void frame(const char* name) {
    tracy::Profiler::SendFrameMark(name);
}

void set_gpu_hooks(const GpuHooks* hooks) {
    gpu_hooks.store(hooks);
}
}  // namespace openrac::profiling
#endif
