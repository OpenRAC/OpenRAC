// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What each frame in flight owns, and the buffer and images a draw binds where it has none.

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <volk.h>

#include "polaris/backends/vulkan/vk_internal.h"

namespace openrac::vk::detail {

namespace {

// Makes frame `f`'s query pools: GPU timers where the queue keeps timestamp bits, and the timed
// passes' fragment counts where the device has pipeline statistics too. False when a pool cannot
// be made.
bool make_frame_queries(Frame& f) {
    // No timestamp bits: no timers and no counts.
    if (!g->timestamp_bits) {
        return true;
    }

    VkQueryPoolCreateInfo queries{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};

    queries.queryType = VK_QUERY_TYPE_TIMESTAMP;
    queries.queryCount = kTimestamps;

    // A pool that cannot be made stops the setup.
    if (!check(vkCreateQueryPool(g->device, &queries, nullptr, &f.timestamps), "timestamp pool")) {
        return false;
    }

    // The timed passes' fragment counts, where the device has pipeline statistics.
    if (!g->features.pipelineStatisticsQuery) {
        return true;
    }

    VkQueryPoolCreateInfo statistics{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};

    statistics.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS;
    statistics.queryCount = kTimestamps / 2;
    statistics.pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;

    return check(vkCreateQueryPool(g->device, &statistics, nullptr, &f.fragments), "fragment pool");
}

// Makes frame `f`'s command pool, its two command buffers (the uploads' and the drawing's), its
// fence, signalled, and its acquire semaphore. False when the pool or buffers cannot be made.
bool make_frame_commands(Frame& f) {
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};

    pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pool.queueFamilyIndex = g->family;

    // Each frame records into a command pool of its own.
    if (!check(vkCreateCommandPool(g->device, &pool, nullptr, &f.pool), "a command pool")) {
        return false;
    }

    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};

    alloc.commandPool = f.pool;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 2;
    std::array<VkCommandBuffer, 2> buffers{};

    // One buffer for the uploads and one for the frame's drawing.
    if (!check(vkAllocateCommandBuffers(g->device, &alloc, buffers.data()), "command buffers")) {
        return false;
    }

    f.upload = buffers[0];
    f.main = buffers[1];
    VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};

    fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    vkCreateFence(g->device, &fence, nullptr, &f.fence);
    const VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};

    vkCreateSemaphore(g->device, &semaphore, nullptr, &f.acquired);

    return true;
}

// Makes the buffer that stands in for unbound vertex, uniform, storage and texel buffers: zeros, with
// (0, 0, 0, 1) as floats and as integers, and a texel view per format a shader may read it as.
bool make_dummy_buffer() {
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};

    info.size = 512;
    info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT
                 | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    VmaAllocationCreateInfo alloc{};

    alloc.usage = VMA_MEMORY_USAGE_AUTO;
    alloc.flags =
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    alloc.requiredFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VmaAllocationInfo got{};

    // The buffer that stands in for unbound vertex, uniform, storage and texel buffers.
    if (!check(
            vmaCreateBuffer(
                g->allocator, &info, &alloc, &g->dummy_buffer, &g->dummy_allocation, &got
            ),
            "the default buffer"
        )) {
        return false;
    }

    auto* bytes = static_cast<std::uint8_t*>(got.pMappedData);

    std::memset(bytes, 0, 512);
    const float one_f[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    const std::uint32_t one_u[4] = {0, 0, 0, 1};

    std::memcpy(bytes + kDefaultFloat, one_f, sizeof one_f);
    std::memcpy(bytes + kDefaultInteger, one_u, sizeof one_u);
    const VkFormat formats[] =
        {VK_FORMAT_R32_UINT,
         VK_FORMAT_R32G32B32A32_UINT,
         VK_FORMAT_R32G32B32A32_SFLOAT,
         VK_FORMAT_R32G32B32A32_SINT};

    // One texel view of the default buffer per format a shader may read it as.
    for (std::size_t i = 0; i < std::size(formats); ++i) {
        VkBufferViewCreateInfo v{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};

        v.buffer = g->dummy_buffer;
        v.format = formats[i];
        v.range = 256;
        vkCreateBufferView(g->device, &v, nullptr, &g->dummy_views[i]);
    }

    return true;
}

}  // namespace

bool make_frames() {
    // Make each frame's upload ring, query pools, command pool and command buffers.
    for (Frame& f : g->frames) {
        // The frame's upload ring, its query pools or its commands could not be made.
        if (!reserve_upload_ring(f) || !make_frame_queries(f) || !make_frame_commands(f)) {
            return false;
        }
    }

    return true;
}

bool make_dummies() {
    // Without the stand-in buffer, unbound buffers have nothing to read.
    if (!make_dummy_buffer()) {
        return false;
    }

    // A texture without an image reads opaque black.
    g->dummy_image = make_image(
        {VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, 4}, 1, 1, 1, VK_SAMPLE_COUNT_1_BIT
    );

    // Without the stand-in texture, unbound samplers have nothing to read.
    if (!g->dummy_image) {
        return false;
    }

    const std::uint8_t black[4] = {0, 0, 0, 0xFF};
    const Slice s = ring_copy(black, 4);
    VkCommandBuffer cmd = upload_cmd();

    copy_to_image(cmd, *g->dummy_image, s, 0, 0, 0, 1, 1);
    barrier(cmd, *g->dummy_image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

    return true;
}

}  // namespace openrac::vk::detail
