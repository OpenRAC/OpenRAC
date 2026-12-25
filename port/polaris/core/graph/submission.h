// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Single-queue submission plans and completion-gated resource ownership.
#pragma once

#include <array>
#include <functional>
#include <memory>

#include "polaris/core/graph/frame_graph.h"

namespace openrac::renderer::graph {

// Opaque backend tokens: the scheduler never dereferences a device object.
struct SemaphoreWait {
    std::uint64_t semaphore = 0;  // Backend semaphore token; 0 for none.
    Stage stages = Stage::All;    // Acquired-image waits currently support All or Transfer.
};

// One command buffer of a submission, with the streams it must follow and its semaphores.
struct CommandStream {
    std::string name;                      // Name used in errors.
    std::uint64_t commands = 0;            // Backend command buffer token; never 0.
    std::vector<unsigned> predecessors{};  // Indices of the streams that must run first.
    std::vector<SemaphoreWait> waits{};    // External semaphores waited on before it runs.
    std::vector<std::uint64_t> signals{};  // External semaphores signalled when it ends.
};

// One queue submit: its command buffers in order, the waits before them, the signals after.
struct SubmissionBatch {
    std::vector<std::uint64_t> commands;  // Command buffer tokens, in run order.
    std::vector<SemaphoreWait> waits;     // Semaphores waited on first.
    std::vector<std::uint64_t> signals;   // Semaphores signalled at the end.
};

// The swapchain image a frame presents, and the semaphore that marks it ready.
struct PresentImage {
    std::uint64_t swapchain = 0;  // Backend swapchain token.
    unsigned image = 0;           // Index of the image in the swapchain.
    std::uint64_t ready = 0;      // Semaphore signalled when the image is ready.
};

// A batch that borrows its lists from the plan that made it.
struct SubmissionBatchView {
    std::span<const std::uint64_t> commands;  // Command buffer tokens, in run order.
    std::span<const SemaphoreWait> waits;     // Semaphores waited on first.
    std::span<const std::uint64_t> signals;   // Semaphores signalled at the end.
};

// The frame's fixed stream order is uploads, rendering, then an optional acquired-image copy.
class FrameSubmissionPlan {
public:
    // Checks the frame's streams and semaphores and builds its batches. `present` and `acquired`
    // may be 0; `signal` is the presentation's ready semaphore when `presentation` is set.
    [[nodiscard]] static Result<FrameSubmissionPlan> compile(
        std::uint64_t upload,
        std::uint64_t draw,
        std::uint64_t present,
        std::uint64_t acquired,
        std::uint64_t signal,
        const std::optional<PresentImage>& presentation
    );

    // Returns 2 when a present stream waits on an acquired image (it gets its own batch), else 1.
    [[nodiscard]] std::size_t batch_count() const;
    // Returns batch `index`, a view into this plan; valid while the plan lives.
    [[nodiscard]] SubmissionBatchView batch(std::size_t index) const;

private:
    // Plans come only from compile().
    FrameSubmissionPlan() = default;
    // Upload, draw and present command buffer tokens; present may be 0.
    std::array<std::uint64_t, 3> m_commands{};
    SemaphoreWait m_acquired;    // Wait on the acquired image, before the present copy.
    std::uint64_t m_signal = 0;  // Semaphore signalled when the frame ends; 0 for none.
};

// The batches a SubmissionGraph compiles to, in submit order.
struct SubmissionPlan {
    std::vector<SubmissionBatch> batches;      // Queue submits, in order.
    std::vector<unsigned> order;               // Stream indices in the order they run.
    std::optional<PresentImage> presentation;  // Image to present after the batches, if any.
};

// A single queue's command-stream DAG. External acquisition waits belong to the
// first stream that touches the acquired image, not unrelated earlier work.
class SubmissionGraph {
public:
    // Adds a stream and returns its index; throws std::length_error past the unsigned range.
    unsigned add_stream(CommandStream stream);

    // Sets the image to present after the streams.
    void present(PresentImage image) { m_presentation = image; }

    // Orders the streams after their predecessors into batches; an error for invalid streams
    // or a cycle.
    [[nodiscard]] Result<SubmissionPlan> compile() const;

private:
    // Streams in the order they were added.
    std::vector<CommandStream> m_streams;
    // Image to present, if any.
    std::optional<PresentImage> m_presentation;
};

// One frame slot's resource ownership. Completion must be established by the
// executor's fence/idle boundary before retirement; a failed submit is not completion.
class SubmissionLifetime {
public:
    SubmissionLifetime() = default;
    ~SubmissionLifetime() = default;
    SubmissionLifetime(const SubmissionLifetime&) = delete;
    SubmissionLifetime& operator=(const SubmissionLifetime&) = delete;
    SubmissionLifetime(SubmissionLifetime&&) = delete;
    SubmissionLifetime& operator=(SubmissionLifetime&&) = delete;
    // Keeps `resource` alive until complete(); a resource already held is kept once.
    void retain(std::shared_ptr<void> resource);
    // Queues `destroy` to run at complete(); throws std::invalid_argument when it is empty.
    void retire(std::function<void()> destroy);

    // Marks the held resources as in use by a submission.
    void submitted() { m_pending = true; }

    // Runs the destroy callbacks and drops the held resources, unless a submission is pending
    // and `gpu_complete` is false, which is an error.
    [[nodiscard]] Result<void> complete(bool gpu_complete);

    // Returns the number of resources held.
    [[nodiscard]] std::size_t retained() const { return m_resources.size(); }

    // True between submitted() and complete().
    [[nodiscard]] bool pending() const { return m_pending; }

private:
    // True between submitted() and complete().
    bool m_pending = false;
    // Open-addressed membership table. A null slot is empty and there are no
    // individual removals before completion, so the table can be reused as a unit.
    std::vector<void*> m_identities;
    // Resources kept alive until complete().
    std::vector<std::shared_ptr<void>> m_resources;
    // Callbacks run at complete().
    std::vector<std::function<void()>> m_retirements;
};

}  // namespace openrac::renderer::graph
