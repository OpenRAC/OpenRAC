// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The descriptor sets of a draw: its images, buffers and samplers, kept while they stay the same.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <volk.h>

#include "common/profiler.h"
#include "polaris/backends/vulkan/graph/graph_barriers.h"
#include "polaris/backends/vulkan/pipelines/shader_compiler.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/core/settings/render_opt.h"

namespace openrac::vk::detail {

namespace {

// ---- Descriptors ----

VkDescriptorPool new_pool() {
    const VkDescriptorPoolSize sizes[] =
        {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4096},
         {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 4096},
         {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4096},
         {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 2048},
         {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4096},
         {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 32}};
    VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};

    info.maxSets = 2048;
    info.poolSizeCount = static_cast<std::uint32_t>(std::size(sizes));
    info.pPoolSizes = sizes;
    VkDescriptorPool pool = VK_NULL_HANDLE;

    check(vkCreateDescriptorPool(g->device, &info, nullptr, &pool), "a descriptor pool");

    return pool;
}

BufferRef block_buffer(unsigned binding, int size) {
    Buffer* b =
        binding < kUniformBindings ? g->buffers.find(g->state.uniform_bindings[binding]) : nullptr;

    // An unbound or empty block binding reads the dummy buffer.
    if (b == nullptr || b->data.empty()) {
        return {g->dummy_buffer, 0, 256};
    }

    // A buffer shorter than the block is copied into a zero-filled ring slice of the block's size.
    if (b->data.size() < static_cast<std::size_t>(size)) {
        // Shorter than the block: the rest reads as zeros.
        const Slice s = ring(static_cast<VkDeviceSize>(size));

        std::memset(s.data, 0, static_cast<std::size_t>(size));
        std::memcpy(s.data, b->data.data(), b->data.size());
        return {s.buffer, s.offset, static_cast<VkDeviceSize>(size)};
    }

    BufferRef r = resolve(*b);

    r.size = static_cast<VkDeviceSize>(size);

    return r;
}

}  // namespace

// ---- Descriptors ----

VkDescriptorSet allocate_set(VkDescriptorSetLayout layout) {
    Frame& f = frame();

    // Try the frame's pools in turn; the loop ends when a set is allocated or a fresh pool fails.
    while (true) {
        const bool fresh = f.pool_at >= f.pools.size();

        // Past the last pool, add a new one.
        if (f.pool_at >= f.pools.size()) {
            const VkDescriptorPool pool = new_pool();

            // A pool that cannot be made is fatal.
            if (pool == VK_NULL_HANDLE) {
                throw std::runtime_error("cannot allocate Vulkan descriptor pool");
            }

            f.pools.push_back(pool);
        }

        VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};

        info.descriptorPool = f.pools[f.pool_at];
        info.descriptorSetCount = 1;
        info.pSetLayouts = &layout;
        VkDescriptorSet set = VK_NULL_HANDLE;
        const VkResult result = vkAllocateDescriptorSets(g->device, &info, &set);

        // A set from this pool ends the search.
        if (result == VK_SUCCESS) {
            ++g->submission.descriptor_sets_allocated;
            return set;
        }

        // Only exhausted/fragmented existing pools justify retrying with a fresh pool.
        if (fresh
            || (result != VK_ERROR_OUT_OF_POOL_MEMORY && result != VK_ERROR_FRAGMENTED_POOL)) {
            require_success(result, "allocate frame descriptors");
        }

        ++f.pool_at;
    }
}

Texture* sampled_texture(const Program& p, std::size_t i) {
    const ProgramUniform& uniform = p.compiled.uniforms[i];

    // The shader samples unit 13 only when the upscaled material is ready.
    // Use the same dummy descriptor for capture and binding when that branch is inactive.
    if (p.upscaled_colours_ready_offset >= 0 && uniform.name == "upscaled_texture_colours") {
        std::int32_t ready = 0;

        std::memcpy(&ready, p.uniforms.data() + p.upscaled_colours_ready_offset, sizeof(ready));

        // The flag is clear, so this draw samples the dummy texture.
        if (ready == 0) {
            return nullptr;
        }
    }

    const int unit = std::clamp(p.units[i], 0, kUnits - 1);
    const auto& state = g->state;

    // Match the descriptor path's separate bindings for texel buffers, array images and ordinary
    // textures.
    if (uniform.kind == SamplerKind::Buffer) {
        return g->textures.find(state.unit_buffer[static_cast<std::size_t>(unit)]);
    }

    // Array images have independent bindings even when they share a texture unit with 2D data.
    if (uniform.kind == SamplerKind::Texture2DArray) {
        return g->textures.find(state.unit_array[static_cast<std::size_t>(unit)]);
    }

    return g->textures.find(state.unit_2d[static_cast<std::size_t>(unit)]);
}

namespace {

// Returns the slot of g->dummy_views that stands in for an absent texel buffer of the sampler
// type `type`: one of the shader's numeric type.
std::size_t buffer_fallback_slot(glsl::Type type) {
    // Unsigned and signed integer samplers have their own; any other reads floats.
    if (type == glsl::kUintSamplerBuffer) {
        return 0;
    }

    // A signed integer sampler.
    if (type == glsl::kIntSamplerBuffer) {
        return 3;
    }

    return 2;
}

// Returns the descriptor of a texel buffer sampler: the texture's buffer view, else the dummy of
// the sampler's numeric type.
Sampled sampled_buffer(const ProgramUniform& u, const Texture* t) {
    Sampled out;
    // An absent/incomplete texture must still supply a descriptor with
    // the shader's numeric type, including uniforms behind disabled paths.
    const auto fallback = g->dummy_views[buffer_fallback_slot(u.type)];

    out.texels = t != nullptr ? texel_view(t->buffer, t->buffer_format, fallback) : fallback;

    return out;
}

// Returns the sampling state a texture (`t`, null for the dummy) is read with on `unit`: its own,
// or the sampler object's bound to the unit, with the upscaler's mip bias where it is mipmapped
// and not an integer image.
SamplerParams sampling_params(const Texture* t, int unit, bool integer) {
    SamplerParams params = t != nullptr ? t->params : SamplerParams{};

    // A sampler object bound to the unit replaces the texture's own sampling state.
    if (const SamplerParams* own =
            g->samplers.find(g->state.unit_sampler[static_cast<std::size_t>(unit)])) {
        params = *own;
    }

    // Mipmapped textures take the upscaler's mip bias (set_texture_lod_bias).
    if (params.mipmapped && !integer) {
        params.lod_bias = g->texture_lod_bias;
    }

    return params;
}

}  // namespace

Sampled sampled(
    const Program& p,
    std::size_t i,
    bool fallback_only,
    bool reuse_image,
    DrawSubmissionProfile* profile
) {
    const ProgramUniform& u = p.compiled.uniforms[i];
    const int unit = std::clamp(p.units[i], 0, kUnits - 1);
    const Texture* t = fallback_only ? nullptr : sampled_texture(p, i);

    // Texel buffer samplers take a buffer view, not an image.
    if (u.kind == SamplerKind::Buffer) {
        return sampled_buffer(u, t);
    }

    Sampled out;
    Image* image = t != nullptr && t->image ? t->image.get() : g->dummy_image.get();

    const bool integer =
        image->format == VK_FORMAT_R32_UINT || image->format == VK_FORMAT_R32G32B32A32_UINT;
    const SamplerParams params = sampling_params(t, unit, integer);

    const int base = t != nullptr ? t->base_level : 0;
    const int top = t != nullptr ? t->max_level : 0;
    SampledImageLookup* lookup = nullptr;

    // Look the image up in the texture's cache of what it resolved to last.
    if ((reuse_image || profile) && image->serial != 0) {
        lookup = t != nullptr ? &t->lookup : &g->scratch.missing_texture;
        const bool same = lookup->image_serial == image->serial && lookup->base == base
                          && lookup->top == top && lookup->params == params;

        // Profiling counts lookups and matches.
        if (profile) {
            ++profile->image_lookups;
            profile->image_lookup_matches += same;
        }

        // The same image and sampling state as last time.
        if (same) {
            // With reuse on, return the cached view and sampler.
            if (reuse_image) {
                return lookup->resolved;
            }

            // The audit reference still resolves the image, without rewriting an unchanged key.
            lookup = nullptr;
        }
    }

    out.image = image;
    out.view = sample_view(*image, base, top);
    out.range = sampled_range(*image, base, top);
    out.sampler = sampler_for(params, integer);

    // Keep this result for the texture's next lookup.
    if (lookup) {
        *lookup = {image->serial, base, top, params, out};
    }

    return out;
}

namespace {

// Forgets program `p`'s sets of an earlier frame and uploads its default uniforms when they
// changed or the frame is new: the start of descriptors() on either path.
void begin_program_sets(Program& p) {
    const CompiledProgram& c = p.compiled;

    // A new frame: the sets of the last were made from pools that are reset with their frame.
    if (p.last_set_frame != g->frame_count) {
        // Pools and ring allocations retire together after the frame-slot fence.
        p.descriptor_sets.clear();
        p.set_cache.clear();
        p.last_set = VK_NULL_HANDLE;
    }

    // The default uniforms go into the frame's ring when they changed, or once a frame.
    if (c.default_binding >= 0 && (p.uniforms_dirty || p.uniforms_frame != g->frame_count)) {
        const Slice s = ring_copy(p.uniforms.data(), static_cast<std::size_t>(c.default_size));

        p.uniforms_buffer = s.buffer;
        p.uniforms_offset = s.offset;
        p.uniforms_frame = g->frame_count;
        p.uniforms_dirty = false;
        ++g->submission.uniform_uploads;
        g->submission.uniform_upload_bytes += static_cast<std::size_t>(c.default_size);
    }
}

// Fills `blocks` with what program `p`'s uniform blocks and storage blocks bind now, in that
// order, and `key` with the set's key: the uniforms' buffer and offset, then each block's buffer,
// offset and size, then each sampler's view, sampler and texel view.
void descriptor_key(
    const Program& p,
    std::span<const Sampled> samplers,
    std::vector<BufferRef>& blocks,
    std::vector<std::uint64_t>& key,
    std::span<const BufferRef> storage
) {
    const CompiledProgram& c = p.compiled;

    blocks.clear();
    key.clear();

    // Each uniform block at its binding point.
    for (std::size_t i = 0; i < c.blocks.size(); ++i) {
        blocks.push_back(block_buffer(p.block_bindings[i], c.blocks[i].size));
    }

    // Each storage block, or the dummy buffer when its binding names no buffer.
    if (!storage.empty()) {
        blocks.insert(blocks.end(), storage.begin(), storage.end());
    }

    // Storage blocks after the ones given come from their binding, or the dummy buffer.
    for (const auto& block : std::span(c.storage).subspan(storage.size())) {
        auto* b = block.binding >= 0 && block.binding < kUniformBindings
                      ? g->buffers.find(g->state.storage_bindings[block.binding])
                      : nullptr;
        blocks.push_back(b ? resolve(*b) : dummy_buffer_ref());
    }

    // A dynamic uniform buffer's offset is given at the bind, so it is not part of the set.
    key.push_back(reinterpret_cast<std::uint64_t>(p.uniforms_buffer));
    key.push_back(p.dynamic_uniforms ? 0 : p.uniforms_offset);

    // The blocks' ranges.
    for (const BufferRef& b : blocks) {
        key.push_back(reinterpret_cast<std::uint64_t>(b.buffer));
        key.push_back(b.offset);
        key.push_back(b.size);
    }

    // The samplers' descriptors.
    for (const Sampled& s : samplers) {
        key.push_back(reinterpret_cast<std::uint64_t>(s.view));
        key.push_back(reinterpret_cast<std::uint64_t>(s.sampler));
        key.push_back(reinterpret_cast<std::uint64_t>(s.texels));
    }
}

// Adds to `scratch` one write of `type` at `binding` of `set` and returns it for its info pointer.
VkWriteDescriptorSet& add_write(
    DrawScratch& scratch, VkDescriptorSet set, int binding, VkDescriptorType type
) {
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};

    w.dstSet = set;
    w.dstBinding = static_cast<std::uint32_t>(binding);
    w.descriptorCount = 1;
    w.descriptorType = type;
    scratch.writes.push_back(w);

    return scratch.writes.back();
}

// Adds to `scratch` the writes of program `p`'s default uniforms, uniform blocks and storage
// blocks (after the uniform blocks in `blocks`) into `set`.
void write_buffers(
    const Program& p, VkDescriptorSet set, std::span<const BufferRef> blocks, DrawScratch& scratch
) {
    const CompiledProgram& c = p.compiled;
    std::vector<VkDescriptorBufferInfo>& buffer_infos = scratch.buffer_infos;

    // The default uniforms, dynamic or at their ring offset.
    if (c.default_binding >= 0) {
        buffer_infos.push_back(
            {p.uniforms_buffer,
             p.dynamic_uniforms ? 0 : p.uniforms_offset,
             static_cast<VkDeviceSize>(c.default_size)}
        );
        add_write(
            scratch,
            set,
            c.default_binding,
            p.dynamic_uniforms ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC
                               : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
        )
            .pBufferInfo = &buffer_infos.back();
    }

    // The uniform blocks.
    for (std::size_t i = 0; i < c.blocks.size(); ++i) {
        buffer_infos.push_back({blocks[i].buffer, blocks[i].offset, blocks[i].size});
        add_write(scratch, set, c.blocks[i].binding, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
            .pBufferInfo = &buffer_infos.back();
    }

    // The storage blocks, after the uniform blocks in `blocks`.
    for (std::size_t i = 0; i < c.storage.size(); ++i) {
        const auto& b = blocks[c.blocks.size() + i];

        buffer_infos.push_back({b.buffer, b.offset, b.size});
        add_write(scratch, set, c.storage[i].binding, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
            .pBufferInfo = &buffer_infos.back();
    }
}

// Adds to `scratch` the writes of program `c`'s samplers into `set`, in the order `samplers`
// holds them.
void write_samplers(
    const CompiledProgram& c,
    VkDescriptorSet set,
    std::span<const Sampled> samplers,
    DrawScratch& scratch
) {
    std::size_t at = 0;

    // Each sampler uniform with a binding, in the order `samplers` holds them.
    for (const ProgramUniform& u : c.uniforms) {
        // Not a sampler, or one the compiler gave no binding.
        if (!u.sampler || u.binding < 0) {
            continue;
        }

        const Sampled& s = samplers[at++];

        // A buffer texture is a texel view; the rest an image and its sampler.
        if (u.kind == SamplerKind::Buffer) {
            add_write(scratch, set, u.binding, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER)
                .pTexelBufferView = &s.texels;
        } else {
            scratch.image_infos.push_back(
                {s.sampler, s.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}
            );
            add_write(scratch, set, u.binding, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)
                .pImageInfo = &scratch.image_infos.back();
        }
    }
}

// Writes into the new `set` program `p`'s default uniforms, `blocks` and `samplers`, through
// `scratch`'s writes and infos.
void write_set(
    const Program& p,
    VkDescriptorSet set,
    std::span<const BufferRef> blocks,
    std::span<const Sampled> samplers,
    DrawScratch& scratch
) {
    std::vector<VkWriteDescriptorSet>& writes = scratch.writes;

    writes.clear();
    scratch.buffer_infos.clear();
    scratch.image_infos.clear();

    // The writes point into the infos, so these must not grow while they are filled.
    scratch.buffer_infos.reserve(blocks.size() + 1);
    scratch.image_infos.reserve(samplers.size());
    write_buffers(p, set, blocks, scratch);
    write_samplers(p.compiled, set, samplers, scratch);
    vkUpdateDescriptorSets(
        g->device, static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr
    );
    g->submission.descriptor_writes += writes.size();
}

// The reference path of descriptors(), as it was before R-04: its key, blocks, writes and infos
// are vectors of its own, and Program::descriptor_sets is keyed by a copy of the key.
VkDescriptorSet descriptors_reference(
    Program& p, std::span<const Sampled> samplers, std::span<const BufferRef> storage
) {
    // A program with no descriptor set layout has no set.
    if (p.set_layout == VK_NULL_HANDLE) {
        return VK_NULL_HANDLE;
    }

    begin_program_sets(p);

    std::vector<BufferRef> blocks;
    std::vector<std::uint64_t> key;

    descriptor_key(p, samplers, blocks, key, storage);

    // The same key as the program's last set this frame reuses it.
    if (p.last_set != VK_NULL_HANDLE && p.last_set_frame == g->frame_count && key == p.last_key) {
        ++g->submission.descriptor_reuses;
        return p.last_set;
    }

    // With reuse on, a set made before for the same key is used again.
    if (reuse_uniforms()) {
        const auto found = p.descriptor_sets.find(key);

        // A set made before for the same key.
        if (found != p.descriptor_sets.end()) {
            p.last_key = std::move(key);
            p.last_set = found->second;
            ++g->submission.descriptor_reuses;
            return p.last_set;
        }
    }

    const VkDescriptorSet set = allocate_set(p.set_layout);

    // No set could be allocated.
    if (set == VK_NULL_HANDLE) {
        return VK_NULL_HANDLE;
    }

    // The writes and infos are the reference path's own, not the draw scratch's.
    DrawScratch own;

    write_set(p, set, blocks, samplers, own);
    ++g->submission.descriptor_sets;

    // Keep up to 256 sets per program for reuse.
    if (reuse_uniforms() && p.descriptor_sets.size() < 256) {
        p.descriptor_sets.emplace(key, set);
    }

    p.last_key = std::move(key);
    p.last_set = set;
    p.last_set_frame = g->frame_count;

    return set;
}

// ---- Descriptor sets kept across frames (R-14) ----

// Returns whether `buffer` lives as long as the backend: a pinned ring chunk, the dummy buffer,
// or none. A set naming only such buffers can be kept; a buffer's may be deleted and its
// handle given out again.
bool long_lived_buffer(VkBuffer buffer) {
    // None, or the zeros every unbound input reads.
    if (buffer == VK_NULL_HANDLE || buffer == g->dummy_buffer) {
        return true;
    }

    // Only a slot's normal first chunk is pinned when trimming is active.
    for (const Frame& f : g->frames) {
        // With ring trimming on, only a frame's first full-size chunk is pinned.
        if (ring_trim_enabled()) {
            // The buffer is the frame's pinned first chunk.
            if (!f.chunks.empty() && f.chunks.front().size == kChunk
                && f.chunks.front().buffer == buffer) {
                return true;
            }

            continue;
        }

        // Without trimming, every chunk of the frame is pinned.
        for (const Chunk& c : f.chunks) {
            // This one.
            if (c.buffer == buffer) {
                return true;
            }
        }
    }

    return false;
}

// Returns whether the texel view `view` lives as long as the backend: none, or a dummy view.
bool long_lived_texels(VkBufferView view) {
    return view == VK_NULL_HANDLE
           || std::ranges::find(g->dummy_views, view) != std::end(g->dummy_views);
}

// Fills `out` with the key a set of program `p` binding `blocks` and `samplers` is kept under:
// the program's serial, the set's `key`, then each sampled image's serial. False when the set
// names a resource that may die and give its handle to another (a buffer, a texture buffer):
// such a set is made each frame, as before.
bool persistent_key(
    const Program& p,
    std::span<const BufferRef> blocks,
    std::span<const Sampled> samplers,
    std::span<const std::uint64_t> key,
    std::vector<std::uint64_t>& out
) {
    // The default uniforms come from the ring, but a program may bind none.
    if (!long_lived_buffer(p.uniforms_buffer)) {
        return false;
    }

    // Each block's buffer.
    for (const BufferRef& block : blocks) {
        // A buffer: not kept.
        if (!long_lived_buffer(block.buffer)) {
            return false;
        }
    }

    // Each sampler's texel view and image.
    for (const Sampled& s : samplers) {
        // A texture buffer's view, or an image destroy_image_now emptied.
        if (!long_lived_texels(s.texels) || (s.image != nullptr && s.image->serial == 0)) {
            return false;
        }
    }

    out.clear();
    out.push_back(p.serial);
    out.insert(out.end(), key.begin(), key.end());

    // The images by their serials, which no later image takes.
    for (const Sampled& s : samplers) {
        out.push_back(s.image != nullptr ? s.image->serial : 0);
    }

    return true;
}

// Makes a pool for kept sets, of PersistentSets::kPoolSets sets that can be freed one by one.
VkDescriptorPool new_persistent_pool() {
    constexpr std::uint32_t kSets = PersistentSets::kPoolSets;

    // Each set binds a few of each kind at most (assumed: the port's programs bind up to a
    // handful of blocks and samplers), so twice the sets of each.
    const VkDescriptorPoolSize sizes[] =
        {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2 * kSets},
         {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, kSets},
         {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4 * kSets},
         {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, kSets},
         {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kSets}};
    VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};

    info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    info.maxSets = kSets;
    info.poolSizeCount = static_cast<std::uint32_t>(std::size(sizes));
    info.pPoolSizes = sizes;
    VkDescriptorPool pool = VK_NULL_HANDLE;

    check(vkCreateDescriptorPool(g->device, &info, nullptr, &pool), "a descriptor pool");

    return pool;
}

// Allocates a set of `layout` from the kept sets' pools, making a pool when all are full; null
// with `pool` untouched when none can be made. `pool` is set to the pool it came from.
VkDescriptorSet allocate_persistent(VkDescriptorSetLayout layout, VkDescriptorPool& pool) {
    PersistentSets& kept = g->persistent_sets;
    VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};

    info.descriptorSetCount = 1;
    info.pSetLayouts = &layout;

    // The newest pool first, then a new one: older pools have room only where sets were freed.
    for (int attempt = 0; attempt < 2; ++attempt) {
        // No pool, or the newest is full: one more.
        if (attempt == 1 || kept.pools.empty()) {
            const VkDescriptorPool fresh = new_persistent_pool();

            // The device cannot make another.
            if (fresh == VK_NULL_HANDLE) {
                return VK_NULL_HANDLE;
            }

            kept.pools.push_back(fresh);
        }

        info.descriptorPool = kept.pools.back();
        VkDescriptorSet set = VK_NULL_HANDLE;

        // Allocated.
        if (vkAllocateDescriptorSets(g->device, &info, &set) == VK_SUCCESS) {
            ++g->submission.descriptor_sets_allocated;
            pool = info.descriptorPool;
            return set;
        }
    }

    return VK_NULL_HANDLE;
}

// Frees the kept set bound least recently, if no frame in flight may still use it. False when
// every set was bound too recently: the new one is then not kept.
bool evict_persistent_set() {
    PersistentSets& kept = g->persistent_sets;
    auto oldest = kept.sets.end();

    // The set bound longest ago.
    for (auto it = kept.sets.begin(); it != kept.sets.end(); ++it) {
        // Older than the oldest so far.
        if (oldest == kept.sets.end() || it->second.used_frame < oldest->second.used_frame) {
            oldest = it;
        }
    }

    // A frame still in flight may bind it: the kFrames before this one.
    if (oldest == kept.sets.end()
        || oldest->second.used_frame + static_cast<std::uint64_t>(kFrames) >= g->frame_count) {
        return false;
    }

    vkFreeDescriptorSets(g->device, oldest->second.pool, 1, &oldest->second.set);
    kept.sets.erase(oldest);

    return true;
}

// Returns the kept set of program `p` for `blocks` and `samplers`, whose per-frame key is `key`,
// making and writing it when there is none; null when the set may not be kept (persistent_key)
// or cannot be made, and the caller makes one for this frame.
VkDescriptorSet persistent_set(
    Program& p,
    std::span<const BufferRef> blocks,
    std::span<const Sampled> samplers,
    std::span<const std::uint64_t> key
) {
    PersistentSets& kept = g->persistent_sets;

    // A set of resources that may die is not kept.
    if (!persistent_key(p, blocks, samplers, key, kept.key)) {
        return VK_NULL_HANDLE;
    }

    const std::string_view bytes(
        reinterpret_cast<const char*>(kept.key.data()), kept.key.size() * sizeof(std::uint64_t)
    );

    // Written in an earlier frame: bound again, unwritten.
    if (const auto found = kept.sets.find(bytes); found != kept.sets.end()) {
        found->second.used_frame = g->frame_count;
        ++g->submission.descriptor_reuses;
        return found->second.set;
    }

    // Full: the least recently bound goes, unless every set was bound too lately.
    if (kept.sets.size() >= PersistentSets::kCapacity && !evict_persistent_set()) {
        return VK_NULL_HANDLE;
    }

    VkDescriptorPool pool = VK_NULL_HANDLE;
    const VkDescriptorSet set = allocate_persistent(p.set_layout, pool);

    // No pool could be made.
    if (set == VK_NULL_HANDLE) {
        return VK_NULL_HANDLE;
    }

    write_set(p, set, blocks, samplers, g->scratch);
    ++g->submission.descriptor_sets;
    kept.sets.emplace(std::string(bytes), PersistentSet{set, pool, g->frame_count});

    return set;
}

// descriptors() with vk-draw-cache: the reference path's sets, found and made with
// Context::scratch's arrays and Program::set_cache, so a set found allocates nothing.
VkDescriptorSet descriptors_cached(
    Program& p, std::span<const Sampled> samplers, std::span<const BufferRef> storage
) {
    begin_program_sets(p);
    DrawScratch& scratch = g->scratch;

    descriptor_key(p, samplers, scratch.blocks, scratch.key, storage);
    const std::span<const std::uint64_t> key = scratch.key;

    // The draw before bound the same resources this frame: its set again.
    if (p.last_set != VK_NULL_HANDLE && p.last_set_frame == g->frame_count
        && std::ranges::equal(key, p.last_key)) {
        ++g->submission.descriptor_reuses;
        return p.last_set;
    }

    const std::uint64_t hash = hash_words(key);

    // A set made earlier this frame for these resources.
    if (reuse_uniforms()) {
        // Found: it becomes the last set.
        if (const VkDescriptorSet found = p.set_cache.find(key, hash); found != VK_NULL_HANDLE) {
            p.last_key.assign(key.begin(), key.end());
            p.last_set = found;
            ++g->submission.descriptor_reuses;
            return p.last_set;
        }
    }

    // A set kept from an earlier frame, or kept from now on (vk-persistent-descriptors).
    VkDescriptorSet set = VK_NULL_HANDLE;

    // Kept sets need the reuse as well: without it every set is made anew, the reference.
    if (reuse_uniforms()
        && renderer::render_opt::enabled(renderer::render_opt::Opt::VkPersistentDescriptors)) {
        set = persistent_set(p, scratch.blocks, samplers, key);
    }

    // Not kept: made for this frame, as before.
    if (set == VK_NULL_HANDLE) {
        set = allocate_set(p.set_layout);

        // The pools are exhausted and a new one could not be made.
        if (set == VK_NULL_HANDLE) {
            return VK_NULL_HANDLE;
        }

        write_set(p, set, scratch.blocks, samplers, scratch);
        ++g->submission.descriptor_sets;
    }

    // Kept for the rest of the frame, unless the reuse is the reference that is switched off.
    if (reuse_uniforms()) {
        p.set_cache.insert(key, hash, set);
    }

    p.last_key.assign(key.begin(), key.end());
    p.last_set = set;
    p.last_set_frame = g->frame_count;

    return set;
}

}  // namespace

VkDescriptorSet descriptors(
    Program& p, std::span<const Sampled> samplers, std::span<const BufferRef> storage
) {
    const profiling::Zone trace("Vulkan descriptors");

    // A program with no resources has no set.
    if (p.set_layout == VK_NULL_HANDLE) {
        return VK_NULL_HANDLE;
    }

    // The allocation-free path, or the reference.
    if (renderer::render_opt::enabled(renderer::render_opt::Opt::VkDrawCache)) {
        return descriptors_cached(p, samplers, storage);
    }

    return descriptors_reference(p, samplers, storage);
}

}  // namespace openrac::vk::detail
