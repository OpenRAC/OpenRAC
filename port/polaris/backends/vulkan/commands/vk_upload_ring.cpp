// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The memory a frame uploads through: its ring of chunks and the textures' staging buffers.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <volk.h>

#include "common/env.h"
#include "polaris/backends/vulkan/vk_internal.h"

namespace openrac::vk::detail {

namespace {

// ---- The frame's ring: vertices, indices, uniforms, texels on their way ----

// Returns the alignment of each ring slice: the largest of the device's offset alignments, and at
// least 256 bytes.
VkDeviceSize ring_alignment() {
    const VkPhysicalDeviceLimits& l = g->properties.limits;

    return std::max<VkDeviceSize>(
        {256,
         l.minUniformBufferOffsetAlignment,
         l.minTexelBufferOffsetAlignment,
         l.optimalBufferCopyOffsetAlignment,
         16}
    );
}

// Makes `c` a host-visible, mapped buffer of `size` bytes for vertices, indices, uniforms, texels
// and copy sources. False when it cannot be allocated.
bool allocate_chunk(Chunk& c, VkDeviceSize size) {
    c.size = size;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};

    info.size = c.size;
    info.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT
                 | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT
                 | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VmaAllocationCreateInfo alloc{};

    alloc.usage = VMA_MEMORY_USAGE_AUTO;
    alloc.flags =
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    alloc.requiredFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VmaAllocationInfo got{};

    // Without the buffer the caller has no chunk to use.
    if (!check(
            vmaCreateBuffer(g->allocator, &info, &alloc, &c.buffer, &c.allocation, &got),
            "a ring buffer"
        )) {
        return false;
    }

    c.mapped = static_cast<std::uint8_t*>(got.pMappedData);

    return true;
}

// Adds a chunk of at least `size` bytes (and at least kChunk) to the end of `f`'s ring.
bool new_chunk(Frame& f, VkDeviceSize size) {
    Frame::UploadChunk c;

    // An allocation failure leaves the ring as it was.
    if (!allocate_chunk(c, std::max(size, kChunk))) {
        return false;
    }

    f.chunks.push_back(c);
    ++g->measures.ring_allocations;

    return true;
}

}  // namespace

// ---- The frame's ring: vertices, indices, uniforms, texels on their way ----

Slice ring(VkDeviceSize size) {
    Frame& f = frame();
    const VkDeviceSize align = ring_alignment();

    // Leave room for alignment without wrapping either the request or its end offset.
    if (size > std::numeric_limits<VkDeviceSize>::max() - align) {
        throw std::length_error("Vulkan upload request exceeds addressable size");
    }

    size = std::max<VkDeviceSize>(size, 4);

    // Takes space from the current chunk, else moves on to the next, else adds a new chunk, until
    // the request fits.
    while (true) {
        // Chunks already made for this slot are reused before a new one is added.
        if (f.chunk_at < f.chunks.size()) {
            auto& c = f.chunks[f.chunk_at];
            const VkDeviceSize at = (f.chunk_used + align - 1) / align * align;

            // The request fits after the aligned offset: take it from this chunk.
            if (at <= c.size && size <= c.size - at) {
                f.chunk_used = at + size;
                c.high_water = f.chunk_used;
                g->measures.ring_bytes += size;
                g->submission.ring_bytes += size;
                return {c.buffer, at, c.mapped + at, size};
            }

            ++f.chunk_at;
            f.chunk_used = 0;
            continue;
        }

        // Every chunk is full, so a new one is added for the request.
        if (!new_chunk(f, size)) {
            throw std::runtime_error("cannot allocate Vulkan upload ring");
        }
    }
}

// Texture copies take the frame slot's staging buffer while it has room. When it is full, a batch
// waits for the GPU and starts the buffer again, and any other copy goes to the ring, so a frame
// never waits. The buffer lives as long as the slot: new upload memory can hold up the GPU for
// tens of milliseconds the first time it is used (seen on Windows), and a copy in play must not.
Slice texture_staging(VkDeviceSize size) {
    const bool batch = g->bulk_texture_upload;

    // A request too big for the staging buffer uses the ring.
    if (size > kTextureStagingBytes) {
        return ring(size);
    }

    prepare_frame();
    Frame& f = frame();
    Chunk& staging = f.bulk_texture_staging;

    // Outside a batch, a slot without the buffer (reserve_upload_ring could not make it) uses
    // the ring.
    if (!staging.buffer && !batch) {
        return ring(size);
    }

    // A batch makes the staging buffer when the slot has none.
    if (!staging.buffer && !allocate_chunk(staging, kTextureStagingBytes)) {
        staging = {};
        throw std::runtime_error("cannot allocate Vulkan bulk texture staging");
    }

    const auto alignment = ring_alignment();
    auto offset = (f.bulk_texture_used + alignment - 1) / alignment * alignment;
    const bool full = offset > staging.size || size > staging.size - offset;

    // Outside a batch, a full buffer sends the copy to the ring.
    if (full && !batch) {
        return ring(size);
    }

    // In a batch, a full buffer is flushed and waited on, then reused from the start.
    if (full) {
        flush_and_wait();
        offset = 0;
    }

    f.bulk_texture_used = offset + size;

    return {staging.buffer, offset, staging.mapped + offset, size};
}

// Compressed texture blocks are already in the GPU's format.
Slice stage_compressed_pixels(const void* pixels, VkDeviceSize size) {
    const Slice staged = texture_staging(size);

    std::memcpy(staged.data, pixels, static_cast<std::size_t>(size));
    return staged;
}

// Called only after the frame fence or at device teardown.
void release_bulk_texture_staging(Frame& f) {
    Chunk& staging = f.bulk_texture_staging;

    // Only a staging buffer that was made is freed.
    if (staging.buffer) {
        vmaDestroyBuffer(g->allocator, staging.buffer, staging.allocation);
        staging = {};
        f.bulk_texture_used = 0;
    }
}

bool ring_trim_enabled() {
    static const bool off = env::flag(env::Var::VkRingTrimOff);

    return !off;
}

bool reserve_upload_ring(Frame& f) {
    // The texture staging buffer is made now, with the slot: copies in play then never need new
    // upload memory (texture_staging). A slot without it copies through the ring.
    if (!allocate_chunk(f.bulk_texture_staging, kTextureStagingBytes)) {
        f.bulk_texture_staging = {};
    }

    // Keep normal frame uploads off the allocator, even after a load first needs overflow.
    return new_chunk(f, kChunk);
}

void reset_upload_ring(Frame& f) {
    // The texture staging buffer stays; the slot's fence has freed its bytes for the next copies.
    f.bulk_texture_used = 0;
    constexpr unsigned kIdleSlotReuses = 60;
    const bool trim = ring_trim_enabled();
    std::size_t retained = 0;

    // Chunks idle for kIdleSlotReuses resets in a row are freed; the first default-sized one stays.
    for (std::size_t index = 0; index < f.chunks.size(); ++index) {
        auto chunk = f.chunks[index];
        const bool pinned = index == 0 && chunk.size == kChunk;
        const auto used = chunk.high_water;
        // A large startup allocation can remain first in the ring and service tiny steady uploads.
        const bool cold = used == 0 || (chunk.size > kChunk && used <= kChunk);

        chunk.idle_reuses = cold ? std::min(chunk.idle_reuses + 1, kIdleSlotReuses) : 0;

        // A chunk idle long enough is freed when trimming is on; the rest are kept, compacted to
        // the front.
        if (trim && !pinned && chunk.idle_reuses == kIdleSlotReuses) {
            vmaDestroyBuffer(g->allocator, chunk.buffer, chunk.allocation);
            ++g->measures.ring_retirements;
            g->measures.ring_retired_bytes += chunk.size;
        } else {
            chunk.high_water = 0;
            f.chunks[retained++] = chunk;
        }
    }

    f.chunks.resize(retained);
    f.chunk_at = 0;
    f.chunk_used = 0;
}

Slice ring_copy(const void* data, VkDeviceSize size) {
    Slice s = ring(size);

    // Copy only when there is somewhere to copy from and to.
    if (s.data != nullptr && data != nullptr && size > 0) {
        std::memcpy(s.data, data, static_cast<std::size_t>(size));
    }

    return s;
}

// ---- Command buffers and the order of things ----

VkCommandBuffer upload_cmd() {
    const Frame& f = frame();

    g->upload_used = true;
    return f.upload;
}

}  // namespace openrac::vk::detail
