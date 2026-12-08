// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Executes graph submission and presentation plans on a native queue.
#pragma once

#include <volk.h>

#include "renderer/graph/submission.h"

namespace openrac::vkgl {

// Lowers a compiled submission plan into VkSubmitInfo batches and submits them to `queue` in
// one call, signalling `completion` when done. Only the queue executor does this lowering. The
// plan owns the batch order and where external waits and signals go, with their stages. Returns
// the submit's result, or VK_ERROR_VALIDATION_FAILED_EXT when a wait uses a stage other than
// transfer or all commands; nothing is submitted then.
[[nodiscard]] VkResult submit_graph_queue(
    VkQueue queue, const renderer::graph::SubmissionPlan& plan, VkFence completion
);
// The same for a frame's plan, which fits in fixed arrays: at most two batches, three commands
// and one wait and one signal.
[[nodiscard]] VkResult submit_graph_queue(
    VkQueue queue, const renderer::graph::FrameSubmissionPlan& plan, VkFence completion
);
// Presents `image` on `queue` once its ready semaphore signals. `extensions` is the pNext chain
// for VkPresentInfoKHR, or null. Returns the present's result.
[[nodiscard]] VkResult present_graph_queue(
    VkQueue queue, const renderer::graph::PresentImage& image, const void* extensions = nullptr
);

}  // namespace openrac::vkgl
