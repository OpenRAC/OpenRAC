// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Orders command streams and retires resource owners after submission completion.
#include "polaris/core/graph/submission.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <unordered_set>

#include "polaris/core/graph/breadcrumbs.h"

namespace openrac::renderer::graph {

namespace {
// True when the image has a swapchain and a ready semaphore that the frame signals.
bool matches_presentation(const PresentImage& image, bool has_signal) {
    return image.swapchain && image.ready && has_signal;
}

// Rejects invalid stream edges and external binary semaphores before scheduling work.
Result<void> validate_streams(
    std::span<const CommandStream> streams, const std::optional<PresentImage>& presentation
) {
    std::unordered_set<std::uint64_t> commands;
    std::unordered_set<std::uint64_t> waits;
    std::unordered_set<std::uint64_t> signals;

    // Each stream needs its own command buffer, valid predecessors and unique semaphores.
    for (const auto& stream : streams) {
        // A stream with no command buffer, or one another stream already uses, is refused.
        if (!stream.commands || !commands.insert(stream.commands).second) {
            return unexpected(Error{stream.name + ": missing or repeated command stream"});
        }

        std::unordered_set<unsigned> predecessors;

        // Each predecessor must name another stream once.
        for (const auto predecessor : stream.predecessors) {
            // An index past the streams, or one listed twice, is refused.
            if (predecessor >= streams.size() || !predecessors.insert(predecessor).second) {
                return unexpected(Error{stream.name + ": invalid or repeated predecessor"});
            }
        }

        // Each wait needs a semaphore, waits at all stages or at transfer, and is not repeated.
        for (const auto& wait : stream.waits) {
            // A wait with no semaphore, another stage, or a semaphore already waited on is refused.
            if (!wait.semaphore || (wait.stages != Stage::All && wait.stages != Stage::Transfer)
                || !waits.insert(wait.semaphore).second) {
                return unexpected(Error{stream.name + ": invalid or repeated semaphore wait"});
            }
        }

        // Each signal needs a semaphore and is not repeated.
        for (const auto signal : stream.signals) {
            // A null semaphore, or one already signalled, is refused.
            if (!signal || !signals.insert(signal).second) {
                return unexpected(Error{stream.name + ": invalid or repeated semaphore signal"});
            }
        }
    }

    // These binary semaphores cross the submission boundary. Internal queue
    // dependencies are edges, not a wait that can deadlock this same submission.
    for (const auto wait : waits) {
        // A semaphore both waited on and signalled here would never be signalled first.
        if (signals.contains(wait)) {
            return unexpected(Error{"submission waits and signals the same external semaphore"});
        }
    }

    // A presentation needs a swapchain and a ready semaphore that some stream signals.
    if (presentation
        && !matches_presentation(*presentation, signals.contains(presentation->ready))) {
        return unexpected(Error{"presentation has no swapchain or matching producer signal"});
    }

    return {};
}
}  // namespace

// NOLINTNEXTLINE(readability-function-size): public API with six inputs, kept for its callers
Result<FrameSubmissionPlan> FrameSubmissionPlan::compile(
    std::uint64_t upload,
    std::uint64_t draw,
    std::uint64_t present,
    std::uint64_t acquired,
    std::uint64_t signal,
    const std::optional<PresentImage>& presentation
) {
    BreadcrumbScope operation{"graph schedule"};

    // Upload and draw are required and distinct; the present stream is optional but distinct too.
    if (!upload || !draw || upload == draw || present == upload || present == draw) {
        return unexpected(Error{"frame submission has a missing or repeated command stream"});
    }

    // A semaphore both waited on and signalled here would never be signalled first.
    if (acquired && acquired == signal) {
        return unexpected(Error{"submission waits and signals the same external semaphore"});
    }

    // A presentation needs a swapchain and the frame's signal as its ready semaphore.
    if (presentation && !matches_presentation(*presentation, presentation->ready == signal)) {
        return unexpected(Error{"presentation has no swapchain or matching producer signal"});
    }

    FrameSubmissionPlan plan;

    plan.m_commands = {upload, draw, present};
    plan.m_acquired = {acquired, present ? Stage::Transfer : Stage::All};
    plan.m_signal = signal;
    operation.complete();

    return plan;
}

std::size_t FrameSubmissionPlan::batch_count() const {
    return m_commands.back() && m_acquired.semaphore ? 2 : 1;
}

SubmissionBatchView FrameSubmissionPlan::batch(std::size_t index) const {
    const std::span commands{m_commands};
    const bool split = batch_count() == 2;

    // Split, the first batch is upload and draw with no wait; the acquire wait goes on present.
    if (split && index == 0) {
        return {commands.first(2), {}, {}};
    }

    return {
        split ? commands.last(1) : commands.first(m_commands.back() ? 3 : 2),
        {&m_acquired, m_acquired.semaphore ? 1u : 0u},
        {&m_signal, m_signal ? 1u : 0u}
    };
}

unsigned SubmissionGraph::add_stream(CommandStream stream) {
    // The largest unsigned value cannot be a stream index.
    if (m_streams.size() >= std::numeric_limits<unsigned>::max()) {
        throw std::length_error("too many graph command streams");
    }

    const auto index = static_cast<unsigned>(m_streams.size());

    m_streams.push_back(std::move(stream));

    return index;
}

Result<SubmissionPlan> SubmissionGraph::compile() const {
    BreadcrumbScope operation{"graph schedule"};
    SubmissionPlan plan;
    const auto valid = validate_streams(m_streams, m_presentation);

    // Invalid streams are refused before any ordering is tried.
    if (!valid) {
        return unexpected(valid.error());
    }

    plan.presentation = m_presentation;
    std::vector<bool> emitted(m_streams.size());

    // Order the streams so each comes after its predecessors; ends when all are placed.
    while (plan.order.size() < m_streams.size()) {
        unsigned next = static_cast<unsigned>(m_streams.size());

        // Pick the first stream not yet placed whose predecessors all are.
        for (unsigned index = 0; index < m_streams.size(); ++index) {
            // A stream is ready when every predecessor has been placed.
            if (!emitted[index]
                && std::ranges::all_of(m_streams[index].predecessors, [&](unsigned parent) {
                       return emitted[parent];
                   })) {
                next = index;
                break;
            }
        }

        // No ready stream while some remain means the predecessors form a cycle.
        if (next == m_streams.size()) {
            return unexpected(Error{"cycle in graph command-stream dependencies"});
        }

        emitted[next] = true;
        plan.order.push_back(next);
        const auto& stream = m_streams[next];

        // Keep acquisition waits off earlier streams. A signal also closes a
        // batch so it cannot be postponed past later unrelated work.
        if (plan.batches.empty() || !stream.waits.empty() || !plan.batches.back().signals.empty()) {
            plan.batches.emplace_back();
        }

        auto& batch = plan.batches.back();

        batch.commands.push_back(stream.commands);

        // A batch with a wait starts fresh above, so its waits are this stream's.
        if (!stream.waits.empty()) {
            batch.waits = stream.waits;
        }

        batch.signals = stream.signals;
    }

    operation.complete();

    return plan;
}

namespace {
// The table is at most half full. Mix upper hash bits into the index because native
// allocations can have aligned addresses with identical low bits.
void*& identity_slot(std::span<void*> table, void* identity) {
    const auto hash = std::hash<void*>{}(identity);
    auto index = (hash ^ (hash >> 16)) & (table.size() - 1);

    // Linear probing: step to the next slot until the identity or an empty slot is found.
    while (table[index] && table[index] != identity) {
        index = (index + 1) & (table.size() - 1);
    }

    return table[index];
}
}  // namespace

void SubmissionLifetime::retain(std::shared_ptr<void> resource) {
    // An empty pointer has nothing to keep alive.
    if (!resource) {
        return;
    }

    void* const identity = resource.get();

    // A resource already retained is kept once.
    if (!m_identities.empty() && identity_slot(m_identities, identity)) {
        return;
    }

    // Grow the table to stay at most half full, doubling from 64 slots.
    if (m_resources.size() >= m_identities.size() / 2) {
        const auto capacity = m_identities.empty() ? std::size_t{64} : m_identities.size() * 2;
        std::vector<void*> grown(capacity);

        // Reinsert every retained resource into the larger table.
        for (const auto& retained : m_resources) {
            identity_slot(grown, retained.get()) = retained.get();
        }

        m_identities.swap(grown);
    }

    m_resources.push_back(std::move(resource));
    identity_slot(m_identities, identity) = identity;
}

void SubmissionLifetime::retire(std::function<void()> destroy) {
    // An empty callback would fail when it is run at retirement.
    if (!destroy) {
        throw std::invalid_argument("empty graph resource retirement");
    }

    m_retirements.push_back(std::move(destroy));
}

Result<void> SubmissionLifetime::complete(bool gpu_complete) {
    BreadcrumbScope operation{"graph retirement"};

    // Resources of a submitted recording stay until the GPU has finished with it.
    if (m_pending && !gpu_complete) {
        return unexpected(Error{"graph resources are still in use by a submission"});
    }

    m_pending = false;
    // Run callbacks after detaching the old recording's ownership. Destructors
    // may append retirements to the next recording without invalidating iteration.
    auto resources = std::move(m_resources);
    auto retirements = std::move(m_retirements);

    m_resources.clear();
    m_retirements.clear();
    std::ranges::fill(m_identities, nullptr);

    // Run the destroy callbacks of the finished recording.
    for (auto& destroy : retirements) {
        destroy();
    }

    // Release callback captures before their resources, then record retirement completion.
    retirements.clear();
    resources.clear();

    // A callback may have started filling the next recording. Reclaim capacity only when idle.
    if (m_retirements.empty() && m_retirements.capacity() < retirements.capacity()) {
        m_retirements.swap(retirements);
    }

    // Keep the larger storage when no callback started the next recording's list.
    if (m_resources.empty() && m_resources.capacity() < resources.capacity()) {
        m_resources.swap(resources);
    }

    operation.complete();

    return {};
}

}  // namespace openrac::renderer::graph
