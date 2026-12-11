// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// One render job in flight: its owned snapshot cannot be replaced until completion.
#pragma once

#include <cfenv>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <source_location>
#include <string>

#include "common/joining_thread.h"

namespace openrac::stats {
struct FrameContext;
}

namespace openrac::frontend {

// A persistent worker with one slot, including the running job. The producer owns this object.
// Jobs capture their scene data by value. finish() transfers graphics ownership back to the producer.
class RenderWorker {
public:
    // Starts the worker with the producer's floating-point environment.
    RenderWorker();
    // Finishes the last job, stops and joins before any captured graphics owners are destroyed.
    ~RenderWorker();
    RenderWorker(const RenderWorker&) = delete;
    RenderWorker& operator=(const RenderWorker&) = delete;
    RenderWorker(RenderWorker&&) = delete;
    RenderWorker& operator=(RenderWorker&&) = delete;

    // Waits for an empty slot and transfers an owned job. `frame` correlates crash breadcrumbs;
    // -1 means unspecified. Returns false after a worker failure.
    [[nodiscard]] bool submit(
        std::function<void()> job,
        std::string& error,
        std::int64_t frame = -1,
        std::source_location submitted_at = std::source_location::current(),
        stats::FrameContext* profile = nullptr
    );
    // Waits for completion, returning false with a diagnostic on failure.
    [[nodiscard]] bool finish(std::string& error);
    // Waits until completion or a pacing deadline, without consuming the completed job.
    [[nodiscard]] bool ready_until(std::chrono::steady_clock::time_point deadline);

private:
    // Executes jobs without holding the handoff lock; exceptions are returned to the producer.
    void run();
    std::mutex m_mutex;                        // Guards every handoff field below.
    std::condition_variable m_changed;         // Job arrival, completion or shutdown.
    std::function<void()> m_job;               // The queued job owns its snapshot.
    stats::FrameContext* m_profile = nullptr;  // The producer keeps it alive until completion.
    std::int64_t m_frame = -1;                 // Frame of the queued job, guarded by m_mutex.
    std::source_location m_submitted_at;  // Where the queued job was submitted, guarded by m_mutex.
    bool m_busy = false;                  // Includes queued and executing work.
    bool m_stopping = false;              // Set only after the final job completes.
    std::optional<std::string> m_failure;  // A worker failure, reported by finish/submit.
    const std::fenv_t
        m_environment;       // Producer's rounding and denormal mode, fixed before thread startup.
    JoiningThread m_thread;  // Joined before the handoff fields disappear.
};

}  // namespace openrac::frontend
