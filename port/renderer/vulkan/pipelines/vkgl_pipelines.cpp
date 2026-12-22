// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Pipelines and descriptor sets (vkgl_internal.h): GL's vertex formats and fixed-function state as
// Vulkan pipelines, made once for each key and kept in the pipeline cache; the descriptor sets that
// bind a program's textures and blocks; glDispatchCompute and glMemoryBarrier; the warm-up after
// which a pipeline made counts as a hitch (vkgl.h, begin_pipeline_warmup); and the pre-warm, which
// makes a run's pipelines again in the next run on a worker thread, from the manifest of the keys
// made (R-10). The worker's thread runs only create_graphics_pipeline and run_prewarm_worker.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <format>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>
#include <volk.h>

#include "common/profiler.h"
#include "renderer/gl/gl.h"
#include "renderer/settings/render_opt.h"
#include "renderer/vulkan/cache/pipeline_cache_file.h"
#include "renderer/vulkan/graph/graph_barriers.h"
#include "renderer/vulkan/graph/graph_pipeline.h"
#include "renderer/vulkan/graph/prepared_dispatch.h"
#include "renderer/vulkan/graph/surface_batch.h"
#include "renderer/vulkan/pipelines/shader_compiler.h"
#include "renderer/vulkan/vkgl_internal.h"
#include "renderer/world/gl_world.h"

namespace openrac::vkgl::detail {

using namespace openrac::gl;

namespace {

// ---- Pipelines ----

VkBlendFactor blend_factor(GLenum f) {
    // GL blend factors map one to one onto Vulkan's.
    switch (f) {
        case GL_ZERO:
            return VK_BLEND_FACTOR_ZERO;
        case GL_ONE:
            return VK_BLEND_FACTOR_ONE;
        case GL_SRC_COLOR:
            return VK_BLEND_FACTOR_SRC_COLOR;
        case GL_ONE_MINUS_SRC_COLOR:
            return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case GL_SRC_ALPHA:
            return VK_BLEND_FACTOR_SRC_ALPHA;
        case GL_ONE_MINUS_SRC_ALPHA:
            return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case GL_DST_ALPHA:
            return VK_BLEND_FACTOR_DST_ALPHA;
        case GL_ONE_MINUS_DST_ALPHA:
            return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        case GL_DST_COLOR:
            return VK_BLEND_FACTOR_DST_COLOR;
        case GL_ONE_MINUS_DST_COLOR:
            return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
        case GL_CONSTANT_COLOR:
            return VK_BLEND_FACTOR_CONSTANT_COLOR;
        case GL_ONE_MINUS_CONSTANT_COLOR:
            return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
        case GL_CONSTANT_ALPHA:
            return VK_BLEND_FACTOR_CONSTANT_ALPHA;
        case GL_ONE_MINUS_CONSTANT_ALPHA:
            return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
        case 0x0308:
            return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
        default:
            return VK_BLEND_FACTOR_ONE;
    }
}

VkBlendOp blend_op(GLenum e) {
    // GL blend equations map one to one onto Vulkan's blend ops.
    switch (e) {
        case GL_FUNC_SUBTRACT:
            return VK_BLEND_OP_SUBTRACT;
        case GL_FUNC_REVERSE_SUBTRACT:
            return VK_BLEND_OP_REVERSE_SUBTRACT;
        case 0x8007:
            return VK_BLEND_OP_MIN;
        case 0x8008:
            return VK_BLEND_OP_MAX;
        default:
            return VK_BLEND_OP_ADD;
    }
}

VkCompareOp compare_op(GLenum f) {
    // GL depth and stencil functions map one to one onto Vulkan's compare ops.
    switch (f) {
        case GL_NEVER:
            return VK_COMPARE_OP_NEVER;
        case GL_LESS:
            return VK_COMPARE_OP_LESS;
        case GL_EQUAL:
            return VK_COMPARE_OP_EQUAL;
        case GL_LEQUAL:
            return VK_COMPARE_OP_LESS_OR_EQUAL;
        case GL_GREATER:
            return VK_COMPARE_OP_GREATER;
        case GL_NOTEQUAL:
            return VK_COMPARE_OP_NOT_EQUAL;
        case GL_GEQUAL:
            return VK_COMPARE_OP_GREATER_OR_EQUAL;
        default:
            return VK_COMPARE_OP_ALWAYS;
    }
}

VkStencilOp stencil_op(GLenum op) {
    // GL stencil actions map one to one onto Vulkan's stencil ops.
    switch (op) {
        case GL_ZERO:
            return VK_STENCIL_OP_ZERO;
        case wgl::GL_REPLACE:
            return VK_STENCIL_OP_REPLACE;
        case 0x1E02:
            return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
        case 0x1E03:
            return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
        case 0x150A:
            return VK_STENCIL_OP_INVERT;
        case wgl::GL_INCR_WRAP:
            return VK_STENCIL_OP_INCREMENT_AND_WRAP;
        case wgl::GL_DECR_WRAP:
            return VK_STENCIL_OP_DECREMENT_AND_WRAP;
        default:
            return VK_STENCIL_OP_KEEP;
    }
}

VkPrimitiveTopology topology_of(GLenum mode) {
    // GL draw modes map onto Vulkan topologies.
    switch (mode) {
        case GL_POINTS:
            return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
        case GL_LINES:
            return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        case GL_LINE_STRIP:
            return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
        case GL_TRIANGLE_STRIP:
            return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        case GL_TRIANGLE_FAN:
            return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
        default:
            return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

// Keeps the complete graphics key after either cache or pre-warm lookup.
VkPipeline remember_pipeline(Program& program, std::string_view key, VkPipeline pipeline) {
    program.last_pipeline_key.assign(key);
    program.last_pipeline = pipeline;
    return pipeline;
}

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

BufferRef block_buffer(GLuint binding, int size) {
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

// Returns whether `a` and `b` are the same key, byte for byte.
bool same_key(const PipelineKey& a, const PipelineKey& b) {
    // A key is zeroed whole before it is filled, so its bytes, padding included, are the key.
    // NOLINTNEXTLINE(bugprone-suspicious-memory-comparison): zeroed whole, its bytes are the key
    return std::memcmp(&a, &b, sizeof a) == 0;
}

}  // namespace

// ---- Pipelines by key ----

namespace {

// FNV-1a's 64-bit offset basis and prime (documented: the FNV hash's specification).
constexpr std::uint64_t kFnvBasis = 0xcbf29ce484222325u;
constexpr std::uint64_t kFnvPrime = 0x100000001b3u;

// The finaliser of SplitMix64 (documented: Steele, Lea and Flood's SplitMix), which spreads FNV's
// weak low bits over the whole word before they pick a slot.
constexpr std::uint64_t kMixFirst = 0xbf58476d1ce4e5b9u;
constexpr std::uint64_t kMixSecond = 0x94d049bb133111ebu;
constexpr int kMixShiftFirst = 30;
constexpr int kMixShiftSecond = 27;
constexpr int kMixShiftLast = 31;

// The slots PipelineTable starts with, a power of two.
constexpr std::size_t kFirstSlots = 64;

}  // namespace

std::uint64_t hash_words(std::span<const std::uint64_t> words) {
    std::uint64_t hash = kFnvBasis;

    // FNV-1a a word at a time rather than a byte: a key is read once a draw.
    for (const std::uint64_t word : words) {
        hash = (hash ^ word) * kFnvPrime;
    }

    hash = (hash ^ (hash >> kMixShiftFirst)) * kMixFirst;
    hash = (hash ^ (hash >> kMixShiftSecond)) * kMixSecond;

    return hash ^ (hash >> kMixShiftLast);
}

std::uint64_t hash_key(const PipelineKey& key) {
    constexpr std::size_t kWords = sizeof(PipelineKey) / sizeof(std::uint64_t);
    std::array<std::uint64_t, kWords> words{};

    std::memcpy(words.data(), &key, sizeof key);
    return hash_words(words);
}

std::size_t PipelineTable::find_index(const PipelineKey& key, std::uint64_t hash) const {
    // Nothing made yet.
    if (m_slots.empty()) {
        return kNone;
    }

    const std::size_t mask = m_slots.size() - 1;

    // Linear probing from the hash's slot; a free slot ends the search, and the table is never
    // more than half full, so one is always reached.
    for (std::size_t at = hash & mask;; at = (at + 1) & mask) {
        const std::uint32_t slot = m_slots[at];

        // A free slot: the key was never added.
        if (slot == 0) {
            return kNone;
        }

        const std::size_t index = slot - 1;

        // A hash match is only a candidate: the whole key decides, so a collision never returns
        // another key's pipeline.
        if (m_hashes[index] == hash && same_key(m_entries[index].first, key)) {
            return index;
        }
    }
}

const VkPipeline* PipelineTable::find(const PipelineKey& key, std::uint64_t hash) const {
    const std::size_t index = find_index(key, hash);

    return index != kNone ? &m_entries[index].second : nullptr;
}

const VkPipeline* PipelineTable::find_reference(const std::string& key) const {
    const auto found = m_reference.find(key);

    return found != m_reference.end() ? &m_entries[found->second].second : nullptr;
}

void PipelineTable::insert(const PipelineKey& key, std::uint64_t hash, VkPipeline pipeline) {
    m_entries.emplace_back(key, pipeline);
    m_hashes.push_back(hash);

    // The slots are kept at least twice the entries, so a probe meets a free slot soon.
    if (m_entries.size() * 2 > m_slots.size()) {
        rebuild();
        return;
    }

    const std::size_t index = m_entries.size() - 1;

    place(index, hash);
    m_reference.emplace(
        std::string(reinterpret_cast<const char*>(&m_entries[index].first), sizeof key), index
    );
}

VkPipeline PipelineTable::replace(const PipelineKey& key, std::uint64_t hash, VkPipeline pipeline) {
    const std::size_t index = find_index(key, hash);

    // Never made: nothing to replace. Both indexes name the entry, so both find the new one.
    return index != kNone ? std::exchange(m_entries[index].second, pipeline) : VK_NULL_HANDLE;
}

void PipelineTable::rename_program(std::uint64_t from, std::uint64_t to) {
    bool changed = false;

    // Hand each pipeline of the old program serial to the new one.
    for (auto& [key, pipeline] : m_entries) {
        // Only the deleted GL owner's immutable pipelines change ownership.
        if (key.program == from) {
            key.program = to;
            changed = true;
        }
    }

    // Compute-only and never-drawn programs have no graphics keys to reindex.
    if (changed) {
        rebuild();
    }
}

void PipelineTable::place(std::size_t index, std::uint64_t hash) {
    const std::size_t mask = m_slots.size() - 1;
    std::size_t at = hash & mask;

    // The first free slot from the hash's.
    while (m_slots[at] != 0) {
        at = (at + 1) & mask;
    }

    m_slots[at] = static_cast<std::uint32_t>(index + 1);
}

void PipelineTable::rebuild() {
    std::size_t slots = kFirstSlots;

    // The smallest power of two at least twice the entries.
    while (slots < m_entries.size() * 2) {
        slots *= 2;
    }

    m_slots.assign(slots, 0);
    m_hashes.resize(m_entries.size());
    m_reference.clear();

    // Each entry into both indexes again.
    for (std::size_t index = 0; index < m_entries.size(); ++index) {
        const PipelineKey& key = m_entries[index].first;

        m_hashes[index] = hash_key(key);
        place(index, m_hashes[index]);
        m_reference.emplace(std::string(reinterpret_cast<const char*>(&key), sizeof key), index);
    }
}

// ---- A program's descriptor sets by key ----

void DescriptorCache::clear() {
    words.clear();
    items.clear();
    slots.fill(0);
}

VkDescriptorSet DescriptorCache::find(
    std::span<const std::uint64_t> key, std::uint64_t hash
) const {
    constexpr std::size_t kMask = kSlots - 1;

    // Linear probing from the hash's slot; at most half the slots are full, so one is free.
    for (std::size_t at = hash & kMask;; at = (at + 1) & kMask) {
        const std::uint16_t slot = slots[at];

        // A free slot: no set has this key.
        if (slot == 0) {
            return VK_NULL_HANDLE;
        }

        const Item& item = items[slot - 1u];
        const std::span<const std::uint64_t> held(words.data() + item.at, item.size);

        // The hash picks candidates; the key's words decide.
        if (item.hash == hash && std::ranges::equal(held, key)) {
            return item.set;
        }
    }
}

void DescriptorCache::insert(
    std::span<const std::uint64_t> key, std::uint64_t hash, VkDescriptorSet set
) {
    // Full: the reference path stops keeping sets at the same count.
    if (items.size() >= kCapacity) {
        return;
    }

    constexpr std::size_t kMask = kSlots - 1;
    std::size_t at = hash & kMask;

    // The first free slot from the hash's.
    while (slots[at] != 0) {
        at = (at + 1) & kMask;
    }

    items.push_back(
        {hash,
         static_cast<std::uint32_t>(words.size()),
         static_cast<std::uint32_t>(key.size()),
         set}
    );
    words.insert(words.end(), key.begin(), key.end());
    slots[at] = static_cast<std::uint16_t>(items.size());
}

// ---- Pipelines ----

namespace {

// The vertex input formats of one GL component type, by component count: read as raw integers,
// as normalised values and as scaled values. A float type reads the same in each way.
struct VertexFormats {
    GLenum type;                         // The GL component type.
    std::array<VkFormat, 4> integer;     // Read as raw integers.
    std::array<VkFormat, 4> normalized;  // Read as normalised values.
    std::array<VkFormat, 4> scaled;      // Read as scaled values.
};

// The formats of each GL component type the backend reads.
constexpr std::array<VertexFormats, 8> kVertexFormats = {
    VertexFormats{
        GL_FLOAT,
        {VK_FORMAT_R32_SFLOAT,
         VK_FORMAT_R32G32_SFLOAT,
         VK_FORMAT_R32G32B32_SFLOAT,
         VK_FORMAT_R32G32B32A32_SFLOAT},
        {VK_FORMAT_R32_SFLOAT,
         VK_FORMAT_R32G32_SFLOAT,
         VK_FORMAT_R32G32B32_SFLOAT,
         VK_FORMAT_R32G32B32A32_SFLOAT},
        {VK_FORMAT_R32_SFLOAT,
         VK_FORMAT_R32G32_SFLOAT,
         VK_FORMAT_R32G32B32_SFLOAT,
         VK_FORMAT_R32G32B32A32_SFLOAT},
    },
    VertexFormats{
        kGlHalfFloat,
        {VK_FORMAT_R16_SFLOAT,
         VK_FORMAT_R16G16_SFLOAT,
         VK_FORMAT_R16G16B16_SFLOAT,
         VK_FORMAT_R16G16B16A16_SFLOAT},
        {VK_FORMAT_R16_SFLOAT,
         VK_FORMAT_R16G16_SFLOAT,
         VK_FORMAT_R16G16B16_SFLOAT,
         VK_FORMAT_R16G16B16A16_SFLOAT},
        {VK_FORMAT_R16_SFLOAT,
         VK_FORMAT_R16G16_SFLOAT,
         VK_FORMAT_R16G16B16_SFLOAT,
         VK_FORMAT_R16G16B16A16_SFLOAT},
    },
    VertexFormats{
        GL_UNSIGNED_BYTE,
        {VK_FORMAT_R8_UINT, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8B8_UINT, VK_FORMAT_R8G8B8A8_UINT},
        {VK_FORMAT_R8_UNORM,
         VK_FORMAT_R8G8_UNORM,
         VK_FORMAT_R8G8B8_UNORM,
         VK_FORMAT_R8G8B8A8_UNORM},
        {VK_FORMAT_R8_USCALED,
         VK_FORMAT_R8G8_USCALED,
         VK_FORMAT_R8G8B8_USCALED,
         VK_FORMAT_R8G8B8A8_USCALED},
    },
    VertexFormats{
        kGlByte,
        {VK_FORMAT_R8_SINT, VK_FORMAT_R8G8_SINT, VK_FORMAT_R8G8B8_SINT, VK_FORMAT_R8G8B8A8_SINT},
        {VK_FORMAT_R8_SNORM,
         VK_FORMAT_R8G8_SNORM,
         VK_FORMAT_R8G8B8_SNORM,
         VK_FORMAT_R8G8B8A8_SNORM},
        {VK_FORMAT_R8_SSCALED,
         VK_FORMAT_R8G8_SSCALED,
         VK_FORMAT_R8G8B8_SSCALED,
         VK_FORMAT_R8G8B8A8_SSCALED},
    },
    VertexFormats{
        GL_UNSIGNED_SHORT,
        {VK_FORMAT_R16_UINT,
         VK_FORMAT_R16G16_UINT,
         VK_FORMAT_R16G16B16_UINT,
         VK_FORMAT_R16G16B16A16_UINT},
        {VK_FORMAT_R16_UNORM,
         VK_FORMAT_R16G16_UNORM,
         VK_FORMAT_R16G16B16_UNORM,
         VK_FORMAT_R16G16B16A16_UNORM},
        {VK_FORMAT_R16_USCALED,
         VK_FORMAT_R16G16_USCALED,
         VK_FORMAT_R16G16B16_USCALED,
         VK_FORMAT_R16G16B16A16_USCALED},
    },
    VertexFormats{
        GL_SHORT,
        {VK_FORMAT_R16_SINT,
         VK_FORMAT_R16G16_SINT,
         VK_FORMAT_R16G16B16_SINT,
         VK_FORMAT_R16G16B16A16_SINT},
        {VK_FORMAT_R16_SNORM,
         VK_FORMAT_R16G16_SNORM,
         VK_FORMAT_R16G16B16_SNORM,
         VK_FORMAT_R16G16B16A16_SNORM},
        {VK_FORMAT_R16_SSCALED,
         VK_FORMAT_R16G16_SSCALED,
         VK_FORMAT_R16G16B16_SSCALED,
         VK_FORMAT_R16G16B16A16_SSCALED},
    },
    VertexFormats{
        GL_UNSIGNED_INT,
        {VK_FORMAT_R32_UINT,
         VK_FORMAT_R32G32_UINT,
         VK_FORMAT_R32G32B32_UINT,
         VK_FORMAT_R32G32B32A32_UINT},
        {VK_FORMAT_R32_UINT,
         VK_FORMAT_R32G32_UINT,
         VK_FORMAT_R32G32B32_UINT,
         VK_FORMAT_R32G32B32A32_UINT},
        {VK_FORMAT_R32_UINT,
         VK_FORMAT_R32G32_UINT,
         VK_FORMAT_R32G32B32_UINT,
         VK_FORMAT_R32G32B32A32_UINT},
    },
    VertexFormats{
        GL_INT,
        {VK_FORMAT_R32_SINT,
         VK_FORMAT_R32G32_SINT,
         VK_FORMAT_R32G32B32_SINT,
         VK_FORMAT_R32G32B32A32_SINT},
        {VK_FORMAT_R32_SINT,
         VK_FORMAT_R32G32_SINT,
         VK_FORMAT_R32G32B32_SINT,
         VK_FORMAT_R32G32B32A32_SINT},
        {VK_FORMAT_R32_SINT,
         VK_FORMAT_R32G32_SINT,
         VK_FORMAT_R32G32B32_SINT,
         VK_FORMAT_R32G32B32A32_SINT},
    },
};

}  // namespace

VkFormat vertex_format(GLenum type, int size, bool normalized, bool integer) {
    const auto at = static_cast<std::size_t>(std::clamp(size, 1, 4) - 1);
    const auto row = std::ranges::find(kVertexFormats, type, &VertexFormats::type);

    // A type the backend does not read has no format.
    if (row == kVertexFormats.end()) {
        return VK_FORMAT_UNDEFINED;
    }

    // Integer inputs read raw integers; others read normalised or scaled values.
    if (integer) {
        return row->integer[at];
    }

    return normalized ? row->normalized[at] : row->scaled[at];
}

int type_bytes(GLenum type) {
    // Bytes of one component of each GL vertex type.
    switch (type) {
        case GL_UNSIGNED_BYTE:
        case kGlByte:
            return 1;
        case GL_UNSIGNED_SHORT:
        case GL_SHORT:
        case kGlHalfFloat:
            return 2;
        default:
            return 4;
    }
}

int input_kind(std::uint32_t gl_type) {
    // Unsigned integer GL types give 1, signed ones 2, and the rest 0, for float.
    switch (gl_type) {
        case GL_UNSIGNED_INT:
        case 0x8DC6:
        case 0x8DC7:
        case 0x8DC8:
            return 1;
        case GL_INT:
        case 0x8B53:
        case 0x8B54:
        case 0x8B55:
            return 2;
        default:
            return 0;
    }
}

// ---- Pipelines made ahead (R-10) ----

// One line per shader of `pipeline` with the driver's statistics, after `what` (a program and
// its modes, or a compute program) (OPENRAC_VK_PIPELINE_STATS).
void log_executable_statistics(VkPipeline pipeline, std::string_view what) {
    VkPipelineInfoKHR asked{VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR};

    asked.pipeline = pipeline;
    std::uint32_t count = 0;

    // A driver with no executable properties has no statistics to log.
    if (vkGetPipelineExecutablePropertiesKHR(g->device, &asked, &count, nullptr) != VK_SUCCESS) {
        return;
    }

    std::vector<VkPipelineExecutablePropertiesKHR> stages(
        count, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR}
    );
    vkGetPipelineExecutablePropertiesKHR(g->device, &asked, &count, stages.data());

    // One log line per shader stage of the pipeline.
    for (std::uint32_t index = 0; index < count; ++index) {
        VkPipelineExecutableInfoKHR which{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};

        which.pipeline = pipeline;
        which.executableIndex = index;
        std::uint32_t n = 0;

        vkGetPipelineExecutableStatisticsKHR(g->device, &which, &n, nullptr);
        std::vector<VkPipelineExecutableStatisticKHR> stats(
            n, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR}
        );
        vkGetPipelineExecutableStatisticsKHR(g->device, &which, &n, stats.data());
        std::string line;

        // Add each statistic as `name=value`.
        for (std::uint32_t s = 0; s < n; ++s) {
            const auto& stat = stats[s];

            line += std::format(" {}=", std::string_view(stat.name));

            // Each statistic is printed by its own value format.
            switch (stat.format) {
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR:
                    line += stat.value.b32 ? "1" : "0";
                    break;
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR:
                    line += std::to_string(stat.value.i64);
                    break;
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR:
                    line += std::to_string(stat.value.u64);
                    break;
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_FLOAT64_KHR:
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_MAX_ENUM_KHR:
                default:
                    line += std::format("{:.3f}", stat.value.f64);
                    break;
            }
        }

        log::info(
            "vulkan: pipeline stats {} {}:{}", what, std::string_view(stages[index].name), line
        );
    }
}

namespace {

// The keys the manifest holds at most; past it a new key is not added (assumed far above a run's
// few hundred pipelines).
constexpr std::size_t kManifestKeys = 4096;

// The runs a key stays in the manifest without being made or used: a program that is no longer
// built (its shaders changed) leaves the manifest after so many runs.
constexpr std::uint32_t kManifestMaxAge = 8;

// The largest sample count a key may name (VK_SAMPLE_COUNT_64_BIT).
constexpr std::uint32_t kMostSamples = 64;

// Returns whether the pre-warm is on (pipeline-prewarm); off, every pipeline is made at its draw.
bool prewarm_enabled() {
    return renderer::render_opt::enabled(renderer::render_opt::Opt::PipelinePrewarm);
}

// Returns `key`'s bytes, the manifest's index of it.
std::string key_bytes(const PipelineKey& key) {
    return std::string(reinterpret_cast<const char*>(&key), sizeof key);
}

// Returns whether a key read from a manifest is one this device could make: its inputs, its
// viewports and its samples in range. A whole file can still hold a key of another device.
bool plausible_key(const PipelineKey& key) {
    const bool samples =
        key.samples != 0 && key.samples <= kMostSamples && (key.samples & (key.samples - 1)) == 0;
    return key.inputs <= static_cast<std::uint32_t>(kAttributes) && key.viewports >= 1
           && key.viewports <= g->properties.limits.maxViewports && samples
           && key.topology <= VK_PRIMITIVE_TOPOLOGY_PATCH_LIST
           && key.mode_count <= static_cast<std::uint32_t>(kModeConstants);
}

// Logs the driver's statistics of each graphics shader of `pipeline` (OPENRAC_VK_PIPELINE_STATS):
// the program's serial and its mode constants, which a program's link line names.
void log_pipeline_statistics(VkPipeline pipeline, const PipelineKey& k) {
    std::string modes;

    // List the key's mode constants, separated by commas.
    for (std::uint32_t n = 0; n < k.mode_count && n < kModeConstants; ++n) {
        modes += std::to_string(k.mode[n]);
        modes += n + 1 < k.mode_count ? "," : "";
    }

    log_executable_statistics(pipeline, std::format("program {} modes [{}]", k.program, modes));
}

// The specialisation constants of a pipeline: whether the vertex stage's z is Vulkan's already
// (glClipControl GL_ZERO_TO_ONE), the material texture capacity, and every feature mode, fixed by
// this variant for both stages.
struct PipelineConstants {
    VkBool32 zero_to_one;               // kClipZeroToOneConstant.
    std::uint32_t material_textures;    // kMaterialTextureCapacityConstant.
    std::int32_t mode[kModeConstants];  // kModeConstantBase + n.
};

// The constants of a pipeline and where the stages find them. Filled in place: the infos point
// into it.
struct PipelineSpecialisation {
    PipelineConstants values{};                              // The constants' values.
    VkSpecializationMapEntry entries[2 + kModeConstants]{};  // Where each constant is.
    std::uint32_t count = 0;                                 // The entries in use.
    VkSpecializationInfo vertex{};                           // The vertex stage's constants.
    VkSpecializationInfo fragment{};                         // The fragment stage's constants.
};

// Fills `c` with the constants of key `k`: the vertex stage takes all of them, the fragment stage
// all but the first.
void fill_specialisation(const PipelineKey& k, PipelineSpecialisation& c) {
    c.values.zero_to_one = (k.depth_mode & kClipZeroToOne) != 0 ? VK_TRUE : VK_FALSE;
    c.values.material_textures = std::max(1u, g->material_texture_capacity);
    c.entries[0] =
        {kClipZeroToOneConstant, offsetof(PipelineConstants, zero_to_one), sizeof(VkBool32)};
    c.count = 1;

    // Each mode of the key becomes one specialisation constant.
    for (std::uint32_t n = 0; n < std::min<std::uint32_t>(k.mode_count, kModeConstants); ++n) {
        c.values.mode[n] = k.mode[n];
        c.entries[c.count++] =
            {kModeConstantBase + n,
             static_cast<std::uint32_t>(
                 offsetof(PipelineConstants, mode) + std::size_t{n} * sizeof(std::int32_t)
             ),
             sizeof(std::int32_t)};
    }

    // Absent specialization IDs are ignored by shaders without material arrays.
    c.entries[c.count++] =
        {kMaterialTextureCapacityConstant,
         offsetof(PipelineConstants, material_textures),
         sizeof(std::uint32_t)};
    c.vertex = {c.count, c.entries, sizeof c.values, &c.values};
    c.fragment = {c.count - 1, c.entries + 1, sizeof c.values, &c.values};
}

// A pipeline's vertex and fragment stages.
using ShaderStages = std::array<VkPipelineShaderStageCreateInfo, 2>;

// Returns the stages of a pipeline of `vertex_module` and `fragment_module`, with the constants of
// `constants`, which they point at.
ShaderStages shader_stages(
    VkShaderModule vertex_module,
    VkShaderModule fragment_module,
    const PipelineSpecialisation& constants
) {
    return {{
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         nullptr,
         0,
         VK_SHADER_STAGE_VERTEX_BIT,
         vertex_module,
         "main",
         &constants.vertex},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
         nullptr,
         0,
         VK_SHADER_STAGE_FRAGMENT_BIT,
         fragment_module,
         "main",
         constants.count > 1 ? &constants.fragment : nullptr},
    }};
}

// The first six are dynamic in every pipeline; the rest only where the key says the fixed
// state is (R-11): Vulkan 1.3's core extended dynamic state, the items MoltenVK takes in full.
constexpr VkDynamicState kDynamicStates[] =
    {VK_DYNAMIC_STATE_VIEWPORT,
     VK_DYNAMIC_STATE_SCISSOR,
     VK_DYNAMIC_STATE_BLEND_CONSTANTS,
     VK_DYNAMIC_STATE_STENCIL_REFERENCE,
     VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
     VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
     VK_DYNAMIC_STATE_CULL_MODE,
     VK_DYNAMIC_STATE_FRONT_FACE,
     VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
     VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,
     VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
     VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE,
     VK_DYNAMIC_STATE_STENCIL_OP};
constexpr std::uint32_t kAlwaysDynamic = 6;

// The fixed-function state of a pipeline, as Vulkan's create infos. Filled in place: the infos
// point into it.
struct PipelineFixedState {
    VkVertexInputBindingDescription bindings[kAttributes]{};      // One per vertex input.
    VkVertexInputAttributeDescription attributes[kAttributes]{};  // One per vertex input.
    VkPipelineVertexInputStateCreateInfo vertex{
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
    };  // The vertex inputs.
    VkPipelineInputAssemblyStateCreateInfo assembly{
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO
    };  // The topology and restart.
    VkPipelineViewportStateCreateInfo viewport{
        VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO
    };  // The viewport and scissor counts.
    VkPipelineRasterizationStateCreateInfo raster{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO
    };  // The rasteriser.
    VkPipelineMultisampleStateCreateInfo multisample{
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO
    };  // The samples.
    VkPipelineDepthStencilStateCreateInfo depth{
        VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO
    };  // The depth and stencil tests.
    VkPipelineColorBlendAttachmentState blend{};  // The colour attachment's blend.
    VkPipelineColorBlendStateCreateInfo blending{
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO
    };  // The blend state.
    VkPipelineDynamicStateCreateInfo dynamic{
        VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO
    };  // The dynamic state.
};

// Fills the vertex input and input assembly of `s` from key `k`.
void fill_vertex_input(const PipelineKey& k, PipelineFixedState& s) {
    // One binding and one attribute per vertex input of the key.
    for (std::uint32_t i = 0; i < k.inputs; ++i) {
        s.bindings[i] = {
            i,
            k.input[i].stride,
            k.input[i].instanced != 0 ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX
        };
        s.attributes[i] = {k.input[i].location, i, static_cast<VkFormat>(k.input[i].format), 0};
    }

    s.vertex.vertexBindingDescriptionCount = k.inputs;
    s.vertex.pVertexBindingDescriptions = s.bindings;
    s.vertex.vertexAttributeDescriptionCount = k.inputs;
    s.vertex.pVertexAttributeDescriptions = s.attributes;
    s.assembly.topology = static_cast<VkPrimitiveTopology>(k.topology);
    s.assembly.primitiveRestartEnable = k.restart;
}

// Fills the viewport, rasteriser and multisample state of `s` from key `k`.
void fill_raster(const PipelineKey& k, PipelineFixedState& s) {
    s.viewport.viewportCount = k.viewports;
    s.viewport.scissorCount = k.viewports;
    s.raster.polygonMode = k.polygon != 0 ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
    s.raster.cullMode = k.fixed.cull;
    s.raster.frontFace = static_cast<VkFrontFace>(k.fixed.front);
    s.raster.depthClampEnable = (k.depth_mode & kDepthClamp) != 0 ? VK_TRUE : VK_FALSE;
    s.raster.lineWidth = 1.0f;
    s.multisample.rasterizationSamples = static_cast<VkSampleCountFlagBits>(k.samples);
}

// Fills the depth and stencil state of `s` from key `k`.
void fill_depth(const PipelineKey& k, PipelineFixedState& s) {
    VkPipelineDepthStencilStateCreateInfo& depth = s.depth;

    depth.depthTestEnable = k.fixed.depth_test;
    depth.depthWriteEnable = k.fixed.depth_write;
    depth.depthCompareOp = k.fixed.depth_test != 0 ? static_cast<VkCompareOp>(k.fixed.depth_func)
                                                   : VK_COMPARE_OP_ALWAYS;
    depth.stencilTestEnable = k.fixed.stencil;
    depth.front =
        {static_cast<VkStencilOp>(k.fixed.front_ops[0]),
         static_cast<VkStencilOp>(k.fixed.front_ops[1]),
         static_cast<VkStencilOp>(k.fixed.front_ops[2]),
         static_cast<VkCompareOp>(k.fixed.stencil_func),
         0,
         0,
         0};
    depth.back =
        {static_cast<VkStencilOp>(k.fixed.back_ops[0]),
         static_cast<VkStencilOp>(k.fixed.back_ops[1]),
         static_cast<VkStencilOp>(k.fixed.back_ops[2]),
         static_cast<VkCompareOp>(k.fixed.stencil_func),
         0,
         0,
         0};
    depth.maxDepthBounds = 1.0f;
}

// Fills the blend and dynamic state of `s` from key `k`; `colour` when the pass has a colour
// attachment.
void fill_blend(const PipelineKey& k, bool colour, PipelineFixedState& s) {
    VkPipelineColorBlendAttachmentState& blend = s.blend;

    blend.blendEnable = k.blend;
    blend.srcColorBlendFactor = static_cast<VkBlendFactor>(k.src_rgb);
    blend.dstColorBlendFactor = static_cast<VkBlendFactor>(k.dst_rgb);
    blend.colorBlendOp = static_cast<VkBlendOp>(k.equation);
    blend.srcAlphaBlendFactor = static_cast<VkBlendFactor>(k.src_a);
    blend.dstAlphaBlendFactor = static_cast<VkBlendFactor>(k.dst_a);
    blend.alphaBlendOp = static_cast<VkBlendOp>(k.equation);
    blend.colorWriteMask = k.colour_mask;
    s.blending.attachmentCount = colour ? 1 : 0;
    s.blending.pAttachments = &blend;
    s.dynamic.dynamicStateCount = k.dynamic_fixed != 0
                                      ? static_cast<std::uint32_t>(std::size(kDynamicStates))
                                      : kAlwaysDynamic;
    s.dynamic.pDynamicStates = kDynamicStates;
}

// Points `info` at the state of `s`.
void use_fixed_state(PipelineFixedState& s, VkGraphicsPipelineCreateInfo& info) {
    info.pVertexInputState = &s.vertex;
    info.pInputAssemblyState = &s.assembly;
    info.pViewportState = &s.viewport;
    info.pRasterizationState = &s.raster;
    info.pMultisampleState = &s.multisample;
    info.pDepthStencilState = &s.depth;
    info.pColorBlendState = &s.blending;
    info.pDynamicState = &s.dynamic;
}

// Makes `info` a part of a pipeline, `library`: its own stage, if it has one, of `stages`, and
// the attachments' formats in `rendering` only where they belong.
void make_library_part(
    VkGraphicsPipelineLibraryFlagsEXT library,
    const VkPipelineShaderStageCreateInfo* stages,
    VkGraphicsPipelineCreateInfo& info,
    VkPipelineRenderingCreateInfo& rendering
) {
    info.flags = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR;
    const bool pre_raster =
        (library & VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT) != 0;
    const bool fragment = (library & VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT) != 0;

    info.stageCount = pre_raster || fragment ? 1 : 0;
    info.pStages = nullptr;

    // The pre-raster part has the vertex stage, the fragment part the fragment stage.
    if (pre_raster) {
        info.pStages = &stages[0];
    } else if (fragment) {
        info.pStages = &stages[1];
    }

    // The formats are the output's; the shader parts are linked with any.
    if ((library & VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT) == 0) {
        rendering.colorAttachmentCount = 0;
        rendering.depthAttachmentFormat = VK_FORMAT_UNDEFINED;
        rendering.stencilAttachmentFormat = VK_FORMAT_UNDEFINED;
    }
}

// Returns the attachments' formats of key `k` for dynamic rendering; `colour_format` is the key's
// colour format, which the result points at.
VkPipelineRenderingCreateInfo rendering_formats(
    const PipelineKey& k, const VkFormat* colour_format
) {
    const auto depth_format = static_cast<VkFormat>(k.depth_format);
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};

    rendering.colorAttachmentCount = k.colour_format != VK_FORMAT_UNDEFINED ? 1 : 0;
    rendering.pColorAttachmentFormats = colour_format;
    rendering.depthAttachmentFormat = depth_format;
    rendering.stencilAttachmentFormat =
        has_stencil(depth_format) ? depth_format : VK_FORMAT_UNDEFINED;

    return rendering;
}

// Makes the pipeline `info` describes through the shared pipeline cache; null when the driver
// refuses it, whose draws are then skipped, as before a cache existed.
VkPipeline make_graphics_pipeline(const VkGraphicsPipelineCreateInfo& info) {
    VkPipeline pipeline = VK_NULL_HANDLE;

    // A pipeline the driver refuses is null.
    if (!check(
            timed_pipeline_creation([&] {
                return vkCreateGraphicsPipelines(
                    g->device, g->pipeline_cache, 1, &info, nullptr, &pipeline
                );
            }),
            "a pipeline"
        )) {
        pipeline = VK_NULL_HANDLE;
    }

    return pipeline;
}

// A part is given only its own state. Its key (library_key) holds only those fields, so a part
// made for one key is linked into the pipelines of others: state of another part, given here
// from the first key, must not reach it. NVIDIA's driver let the vertex input given to the
// shared output part decide the linked pipelines' vertex input, which drew the wrong vertices.
void keep_part_state(
    VkGraphicsPipelineLibraryFlagsEXT library,
    PipelineFixedState& s,
    VkGraphicsPipelineCreateInfo& info
) {
    const auto has = [library](VkGraphicsPipelineLibraryFlagBitsEXT bit) {
        return (library & bit) != 0;
    };
    const bool vertex_input = has(VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT);
    const bool pre_raster = has(VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT);
    const bool fragment = has(VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT);
    const bool output = has(VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT);

    info.pVertexInputState = vertex_input ? &s.vertex : nullptr;
    info.pInputAssemblyState = vertex_input ? &s.assembly : nullptr;
    info.pViewportState = pre_raster ? &s.viewport : nullptr;
    info.pRasterizationState = pre_raster ? &s.raster : nullptr;
    info.pDepthStencilState = fragment ? &s.depth : nullptr;
    info.pColorBlendState = output ? &s.blending : nullptr;

    // The fragment stage's part takes its samples from the output's (no sample shading here).
    info.pMultisampleState = output ? &s.multisample : nullptr;
}

// Makes the graphics pipeline of key `k` with the stages `vertex_module` and `fragment_module`
// and `layout`, through the shared pipeline cache; null when the driver refuses it. It reads only
// its arguments and the device, so the pre-warm workers call it as the thread that draws does:
// whether the pass has colour and stencil comes from the key's formats (VK_FORMAT_UNDEFINED, 0,
// for none). With `library`, only those parts of it, as a library to link (vk-pipeline-library):
// the same state from the same key, each part taking its own and the driver ignoring the rest.
// Counts nothing: the caller does.
VkPipeline create_graphics_pipeline(
    const PipelineKey& k,
    VkShaderModule vertex_module,
    VkShaderModule fragment_module,
    VkPipelineLayout layout,
    VkGraphicsPipelineLibraryFlagsEXT library = 0
) {
    const bool colour = k.colour_format != VK_FORMAT_UNDEFINED;
    PipelineSpecialisation constants;

    fill_specialisation(k, constants);
    const ShaderStages stages = shader_stages(vertex_module, fragment_module, constants);
    PipelineFixedState state;

    fill_vertex_input(k, state);
    fill_raster(k, state);
    fill_depth(k, state);
    fill_blend(k, colour, state);
    const auto colour_format = static_cast<VkFormat>(k.colour_format);
    VkPipelineRenderingCreateInfo rendering = rendering_formats(k, &colour_format);
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};

    info.pNext = &rendering;
    info.stageCount = 2;
    info.pStages = stages.data();
    VkGraphicsPipelineLibraryCreateInfoEXT part{
        VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_LIBRARY_CREATE_INFO_EXT
    };

    // With pipeline stats on, a whole pipeline keeps its statistics for the log.
    if (g->pipeline_stats && library == 0) {
        info.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
    }

    // A part: its own stage, if it has one, and the attachments' formats only where they belong.
    if (library != 0) {
        part.flags = library;
        part.pNext = &rendering;
        info.pNext = &part;
        make_library_part(library, stages.data(), info, rendering);
    }

    use_fixed_state(state, info);
    info.layout = layout;

    // A part is given only its own state.
    if (library != 0) {
        keep_part_state(library, state, info);
    }

    const VkPipeline pipeline = make_graphics_pipeline(info);

    // With pipeline stats on, a whole pipeline's statistics are logged.
    if (g->pipeline_stats && library == 0 && pipeline != VK_NULL_HANDLE) {
        log_pipeline_statistics(pipeline, k);
    }

    return pipeline;
}

// Returns whether a draw links a new pipeline from parts (vk-pipeline-library): the device links
// them fast and the entry is on; never under the tests' program reuse, whose programs change
// serial.
bool libraries_enabled() {
    return g->libraries.enabled && !g->test_program_reuse
           && renderer::render_opt::enabled(renderer::render_opt::Opt::VkPipelineLibrary);
}

// The four parts a pipeline is linked from (VK_EXT_graphics_pipeline_library).
enum class LibraryPart : std::uint8_t {
    VertexInput,
    PreRaster,
    Fragment,
    Output
};

// Returns the library flag of `part`.
VkGraphicsPipelineLibraryFlagsEXT library_flag(LibraryPart part) {
    // Each library part has its own Vulkan library flag.
    switch (part) {
        case LibraryPart::VertexInput:
            return VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT;
        case LibraryPart::PreRaster:
            return VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT;
        case LibraryPart::Fragment:
            return VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT;
        case LibraryPart::Output:
            return VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT;
    }

    return 0;
}

// Returns the key of `part` of the pipeline of key `k`: only the fields that part's state is made
// from, the others zero, so the pipelines that share a part find the same one. The shader parts
// keep the program's serial; the vertex input and the output are any program's.
PipelineKey library_key(const PipelineKey& k, LibraryPart part) {
    PipelineKey l;

    std::memset(&l, 0, sizeof l);
    l.dynamic_fixed = k.dynamic_fixed;

    // Each part's key keeps only the state that part reads.
    switch (part) {
        case LibraryPart::VertexInput:
            l.topology = k.topology;
            l.restart = k.restart;
            l.inputs = k.inputs;
            std::memcpy(l.input, k.input, sizeof l.input);
            break;
        case LibraryPart::PreRaster:
            l.program = k.program;
            l.polygon = k.polygon;
            // The rasteriser's depth clamp and the vertex stage's specialisation constant
            // (glClipControl's GL_ZERO_TO_ONE) are this part's: left out, a part made for GL's
            // depth was linked into precise depth's pipelines, which then halved z twice.
            l.depth_mode = k.depth_mode;
            l.viewports = k.viewports;
            l.fixed.cull = k.fixed.cull;
            l.fixed.front = k.fixed.front;
            // The stage's mode constants are the part's too (pipeline variants).
            l.mode_count = k.mode_count;
            std::memcpy(l.mode, k.mode, sizeof l.mode);
            break;
        case LibraryPart::Fragment:
            l.program = k.program;
            l.clamp_colour = k.clamp_colour;
            l.mode_count = k.mode_count;
            std::memcpy(l.mode, k.mode, sizeof l.mode);
            l.fixed = k.fixed;
            l.fixed.cull = 0;
            l.fixed.front = 0;
            break;
        case LibraryPart::Output:
            l.blend = k.blend;
            l.src_rgb = k.src_rgb;
            l.dst_rgb = k.dst_rgb;
            l.src_a = k.src_a;
            l.dst_a = k.dst_a;
            l.equation = k.equation;
            l.colour_mask = k.colour_mask;
            l.colour_format = k.colour_format;
            l.depth_format = k.depth_format;
            l.samples = k.samples;
            break;
    }

    return l;
}

// Returns the table of program-independent or program-owned parts `part` is kept in.
std::unordered_map<std::string, VkPipeline>& library_table(LibraryPart part) {
    PipelineLibraries& l = g->libraries;

    // Each part is kept in its own table.
    switch (part) {
        case LibraryPart::VertexInput:
            return l.vertex_input;
        case LibraryPart::PreRaster:
            return l.pre_raster;
        case LibraryPart::Fragment:
            return l.fragment;
        case LibraryPart::Output:
            return l.output;
    }

    return l.output;
}

// Returns the part the pre-warm workers make of `part`, Whole for the parts they do not make.
PrewarmPart prewarm_part(LibraryPart part) {
    // The workers make the two shader parts.
    switch (part) {
        case LibraryPart::PreRaster:
            return PrewarmPart::PreRaster;
        case LibraryPart::Fragment:
            return PrewarmPart::Fragment;
        case LibraryPart::VertexInput:
        case LibraryPart::Output:
            return PrewarmPart::Whole;
    }

    return PrewarmPart::Whole;
}

// Returns the library flag of the part a pre-warm job makes; 0 for a whole pipeline.
VkGraphicsPipelineLibraryFlagsEXT prewarm_library(PrewarmPart part) {
    // A shader part is a library; a whole pipeline is not.
    switch (part) {
        case PrewarmPart::PreRaster:
            return library_flag(LibraryPart::PreRaster);
        case PrewarmPart::Fragment:
            return library_flag(LibraryPart::Fragment);
        case PrewarmPart::Whole:
            return 0;
    }

    return 0;
}

// Returns `part`'s library part, for what the workers made.
LibraryPart library_part(PrewarmPart part) {
    return part == PrewarmPart::PreRaster ? LibraryPart::PreRaster : LibraryPart::Fragment;
}

// Puts whole pipeline `pipeline` of key `key` in place of the one a draw linked for it, which is
// destroyed once the frames recorded with it are done. False when no linked one stands in.
bool replace_linked(const PipelineKey& key, std::uint64_t hash, VkPipeline pipeline) {
    PipelineLibraries& l = g->libraries;
    const VkPipeline* standing = g->pipelines.find(key, hash);

    // Made whole by a draw, or not linked at all.
    if (standing == nullptr || !l.linked.contains(*standing)) {
        return false;
    }

    const VkPipeline old = g->pipelines.replace(key, hash, pipeline);

    l.linked.erase(old);
    ++l.replacements;

    // A program's fast lookup must not hand out the retired pipeline.
    for (auto& [name, program] : g->programs.objects) {
        // A program whose fast lookup holds the old pipeline forgets it.
        if (program.last_pipeline == old) {
            program.last_pipeline = VK_NULL_HANDLE;
            program.last_pipeline_key.clear();
        }
    }

    defer([old] { vkDestroyPipeline(g->device, old, nullptr); });

    return true;
}

// Moves what the workers made into the tables. A whole pipeline whose key is there already keeps
// the one there and is destroyed (a draw made it first while the entry was off), unless the one
// there was linked from parts, which it replaces. A part goes into its library table. `w.mutex`
// must be held; a replaced pipeline is deferred to the frame being recorded.
void take_ready(PipelinePrewarm& w) {
    // Each pipeline or part made; a null one (refused by the driver) is left for the draw to make.
    for (const PrewarmDone& done : w.ready) {
        // Refused: the draw makes it, and logs the refusal again.
        if (done.pipeline == VK_NULL_HANDLE) {
            continue;
        }

        // A part, kept until its program goes.
        if (done.part != PrewarmPart::Whole) {
            auto& table = library_table(library_part(done.part));

            const auto [at, added] = table.try_emplace(key_bytes(done.key), done.pipeline);

            // A draw made it first.
            if (!added) {
                vkDestroyPipeline(g->device, done.pipeline, nullptr);
            }

            continue;
        }

        const std::uint64_t hash = hash_key(done.key);

        // In place of the linked one, or the first for its key.
        if (replace_linked(done.key, hash, done.pipeline)) {
            continue;
        }

        // A draw made it first.
        if (g->pipelines.find(done.key, hash) != nullptr) {
            vkDestroyPipeline(g->device, done.pipeline, nullptr);
            continue;
        }

        g->pipelines.insert(done.key, hash, done.pipeline);
    }

    w.ready.clear();
}

// Moves the job of key `k` and part `part` to the front of `queue`. False when no job has them.
bool move_to_front(std::deque<PrewarmJob>& queue, const PipelineKey& k, PrewarmPart part) {
    const auto found = std::ranges::find_if(queue, [&k, part](const PrewarmJob& job) {
        return job.part == part && same_key(job.key, k);
    });

    // Not queued.
    if (found == queue.end()) {
        return false;
    }

    // Already next.
    if (found == queue.begin()) {
        return true;
    }

    const PrewarmJob job = *found;

    queue.erase(found);
    queue.push_front(job);

    return true;
}

// Returns whether a worker is making key `k`'s `part` now. `w.mutex` must be held.
bool is_making(const PipelinePrewarm& w, const PipelineKey& k, PrewarmPart part) {
    return std::ranges::any_of(w.making, [&k, part](const auto& job) {
        return job.second == part && same_key(job.first, k);
    });
}

// Takes the exact warmed pipeline, waiting if its key is already queued or being built.
std::optional<VkPipeline> prewarm_take(const PipelineKey& k, std::uint64_t hash) {
    // Off: every pipeline is made by its draw.
    if (!prewarm_enabled()) {
        return std::nullopt;
    }

    PipelinePrewarm& w = g->prewarm;
    std::unique_lock lock(w.mutex);

    // Ends when the key is in the table, or is neither queued nor being made.
    for (;;) {
        take_ready(w);

        // Made by a worker.
        if (const VkPipeline* made = g->pipelines.find(k, hash)) {
            return *made;
        }

        const bool queued = move_to_front(w.queue, k, PrewarmPart::Whole);

        // Not the pre-warm's: the draw makes it.
        if (!queued && !is_making(w, k, PrewarmPart::Whole)) {
            return std::nullopt;
        }

        // Waiting costs at most the jobs being made: this key is the next one.
        w.changed.wait(lock);
    }
}

// Returns the part of key `l` (a library_key) the workers made, waiting for it when it is queued
// or being made; null when they have none, and the draw makes it.
VkPipeline library_take(const PipelineKey& l, LibraryPart part) {
    const PrewarmPart job = prewarm_part(part);
    auto& table = library_table(part);
    const std::string bytes = key_bytes(l);

    // Made before, by a draw or by a worker taken in.
    if (const auto found = table.find(bytes); found != table.end()) {
        return found->second;
    }

    // Not a part the workers make.
    if (job == PrewarmPart::Whole) {
        return VK_NULL_HANDLE;
    }

    PipelinePrewarm& w = g->prewarm;
    std::unique_lock lock(w.mutex);

    // Ends when the part is in its table, or is neither queued nor being made.
    for (;;) {
        take_ready(w);

        // Made by a worker.
        if (const auto found = table.find(bytes); found != table.end()) {
            return found->second;
        }

        // Not the pre-warm's: the draw makes it.
        if (!move_to_front(w.queue, l, job) && !is_making(w, l, job)) {
            return VK_NULL_HANDLE;
        }

        w.changed.wait(lock);
    }
}

// Returns `part` of the pipeline of key `k` for program `p`, with fragment stage `fragment`: the
// one made before, or made now through the pipeline cache. Null when the driver refuses it.
VkPipeline library_for(
    const Program& p, const PipelineKey& k, LibraryPart part, VkShaderModule fragment
) {
    const PipelineKey l = library_key(k, part);

    // Made before, or made ahead by a worker.
    if (const VkPipeline made = library_take(l, part); made != VK_NULL_HANDLE) {
        return made;
    }

    // The vertex input and the output name no program, so no layout is theirs.
    const bool shader = part == LibraryPart::PreRaster || part == LibraryPart::Fragment;

    const VkPipeline made = create_graphics_pipeline(
        k, p.vertex, fragment, shader ? p.layout : VK_NULL_HANDLE, library_flag(part)
    );

    // Refused: the draw makes the whole pipeline instead.
    if (made != VK_NULL_HANDLE) {
        library_table(part).emplace(key_bytes(l), made);
    }

    return made;
}

// Links the pipeline of key `k` for program `p` from its four parts, without the driver's
// link-time optimisation, which is what makes it fast (VK_EXT_graphics_pipeline_library's fast
// linking); the whole pipeline is queued for a worker, which replaces it. Null when a part or the
// link is refused, and the draw makes the whole one itself.
void start_workers(PipelinePrewarm& w);

// Before the level loads, queues the whole pipeline of key `k` for a worker once, unless it is
// being made or queued already.
void queue_whole_pipeline(const Program& p, const PipelineKey& k, VkShaderModule fragment) {
    PipelinePrewarm& w = g->prewarm;
    const std::lock_guard lock(w.mutex);

    // Once, before the level loads.
    if (!w.level_loaded && !is_making(w, k, PrewarmPart::Whole)
        && std::ranges::none_of(w.queue, [&k](const PrewarmJob& job) {
               return job.part == PrewarmPart::Whole && same_key(job.key, k);
           })) {
        w.queue.push_back({k, p.vertex, fragment, p.layout, PrewarmPart::Whole});
        start_workers(w);
        w.changed.notify_all();
    }
}

VkPipeline link_pipeline(Program& p, const PipelineKey& k, VkShaderModule fragment) {
    const profiling::Zone trace("Vulkan pipeline link");
    std::array<VkPipeline, 4> parts{};

    // Each part, made before or now; one refused ends the link.
    for (const LibraryPart part :
         {LibraryPart::VertexInput,
          LibraryPart::PreRaster,
          LibraryPart::Fragment,
          LibraryPart::Output}) {
        const VkPipeline made = library_for(p, k, part, fragment);

        // Refused: the whole pipeline is made instead.
        if (made == VK_NULL_HANDLE) {
            return VK_NULL_HANDLE;
        }

        parts[static_cast<std::size_t>(part)] = made;
    }

    VkPipelineLibraryCreateInfoKHR libraries{VK_STRUCTURE_TYPE_PIPELINE_LIBRARY_CREATE_INFO_KHR};

    libraries.libraryCount = static_cast<std::uint32_t>(parts.size());
    libraries.pLibraries = parts.data();
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};

    info.pNext = &libraries;
    info.layout = p.layout;
    VkPipeline pipeline = VK_NULL_HANDLE;

    // A link the driver refuses: the whole pipeline is made instead.
    if (!check(
            timed_pipeline_creation([&] {
                return vkCreateGraphicsPipelines(
                    g->device, g->pipeline_cache, 1, &info, nullptr, &pipeline
                );
            }),
            "a linked pipeline"
        )) {
        return VK_NULL_HANDLE;
    }

    g->libraries.linked.insert(pipeline);
    ++g->libraries.links;
    ++g->submission.pipelines_linked;

    // Upgrade the linked pipeline while loading. During gameplay the linked pipeline
    // already draws the same picture, and the manifest can warm the whole one next time.
    if (prewarm_enabled()) {
        queue_whole_pipeline(p, k, fragment);
    }

    return pipeline;
}

// Adds key `k` of program `p` to the manifest, as made by this run, unless the program has no
// identity or the manifest is full; a key already there becomes this run's again.
void record_manifest_key(const Program& p, const PipelineKey& k) {
    // A compute program, or one linked before the manifest knew it; or a key of the clamped
    // stage (an HDR frame's), which the pre-warm worker cannot make.
    if (p.identity == 0 || k.clamp_colour != 0) {
        return;
    }

    PipelineManifest& manifest = g->manifest;
    ManifestKey entry{k, 0};

    entry.key.program = p.identity;
    std::string bytes = key_bytes(entry.key);

    // Known: made again this run.
    if (const auto found = manifest.index.find(bytes); found != manifest.index.end()) {
        manifest.keys[found->second].age = 0;
        return;
    }

    // Full: older keys are not pushed out by a run's new ones.
    if (manifest.keys.size() >= kManifestKeys) {
        return;
    }

    manifest.index.emplace(std::move(bytes), manifest.keys.size());
    manifest.keys.push_back(entry);
    ++manifest.added;
}

// A pre-warm worker: makes each queued job's pipeline or part, in order, until stop is set. Runs
// on its own thread (PipelinePrewarm::workers) and touches nothing but `w` and the device.
void run_prewarm_worker(PipelinePrewarm& w) {
    profiling::thread_name("Pipeline warmup");
    std::unique_lock lock(w.mutex);

    // Ends when stop_pipeline_prewarm sets stop.
    for (;;) {
        w.changed.wait(lock, [&w] { return w.stop || !w.queue.empty(); });

        // Closing: what is still queued is not made.
        if (w.stop) {
            return;
        }

        const PrewarmJob job = w.queue.front();

        w.queue.pop_front();
        w.making.emplace_back(job.key, job.part);

        // The pipeline is made without the lock, so a draw may queue, find or wait meanwhile.
        lock.unlock();
        const VkGraphicsPipelineLibraryFlagsEXT library = prewarm_library(job.part);

        const VkPipeline pipeline =
            create_graphics_pipeline(job.key, job.vertex, job.fragment, job.layout, library);
        lock.lock();

        w.ready.push_back({job.key, job.part, pipeline});
        ++w.made;
        const auto mine = std::ranges::find_if(w.making, [&job](const auto& made) {
            return made.second == job.part && same_key(made.first, job.key);
        });
        w.making.erase(mine);
        w.changed.notify_all();
    }
}

// Starts the pre-warm workers, if they are not running: one for each two of the CPU's threads,
// from one to four, so that a level's pipelines are made in parallel behind its loading screen
// and the game's own threads keep theirs. `w.mutex` must be held.
void start_workers(PipelinePrewarm& w) {
    // Running until the backend closes.
    if (w.started) {
        return;
    }

#if defined(__ANDROID__)
    // Concurrent mobile driver compilations can exceed the app's memory budget.
    const unsigned count = 1;
#else
    const unsigned threads = std::thread::hardware_concurrency();
    const unsigned count = std::clamp(threads / 2, 1U, 4U);
#endif

    // Each worker's body, on its own thread until stop_pipeline_prewarm.
    for (unsigned n = 0; n < count; ++n) {
        w.workers.emplace_back([&w] { run_prewarm_worker(w); });
    }

    w.started = true;
}

}  // namespace

std::uint64_t pipeline_identity(const Program& p) {
    const CompiledProgram& c = p.compiled;

    // Returns the hash of one stage's SPIR-V words, two to each 64-bit word, and their count.
    const auto stage_hash = [](const std::vector<std::uint32_t>& words) {
        std::uint64_t hash = kFnvBasis;

        // Each pair of words as one, the odd last one alone.
        for (std::size_t n = 0; n < words.size(); n += 2) {
            const std::uint64_t high = n + 1 < words.size() ? words[n + 1] : 0;

            hash = (hash ^ (words[n] | (high << 32U))) * kFnvPrime;
        }

        return hash ^ words.size();
    };

    // The layout follows the material pages and the dynamic uniforms, so they are part of it.
    const std::uint64_t layout = (p.gpu_materials ? 1U : 0U) | (p.dynamic_uniforms ? 2U : 0U);

    const std::array<std::uint64_t, 3> parts =
        {stage_hash(c.vertex), stage_hash(c.fragment), layout};
    const std::uint64_t identity = hash_words(parts);

    // 0 means no identity: a program that hashes to it takes the next value.
    return identity != 0 ? identity : 1;
}

namespace {

// Queues the program's two shader parts as most of its draws take them (filled polygons, one
// viewport, the fixed state dynamic), so that a pipeline first needed mid-frame is only linked,
// unless they are made already. Called with the queue's lock held.
void queue_program_parts(const Program& p, PipelinePrewarm& w) {
    const PipelineLibraries& l = g->libraries;
    PipelineKey part;

    std::memset(&part, 0, sizeof part);
    part.program = p.serial;
    part.polygon = 0;
    part.viewports = 1;
    part.dynamic_fixed = fixed_state_dynamic() ? 1 : 0;
    const std::string bytes = key_bytes(part);

    // Queue the pre-raster part unless it is made already.
    if (!l.pre_raster.contains(bytes)) {
        w.queue.push_back({part, p.vertex, p.fragment, p.layout, PrewarmPart::PreRaster});
    }

    // Queue the fragment part unless it is made already.
    if (!l.fragment.contains(bytes)) {
        w.queue.push_back({part, p.vertex, p.fragment, p.layout, PrewarmPart::Fragment});
    }
}

// Queues each key of this program in the manifest, as a job for this link's serial, but for a
// kept program's pipeline made whole before. Called with the queue's lock held.
void queue_manifest_keys(const Program& p, PipelinePrewarm& w) {
    // Each key of the manifest.
    for (ManifestKey& entry : g->manifest.keys) {
        // Another program's key, or one of a clamped stage (a manifest of an older run).
        if (entry.key.program != p.identity || entry.key.clamp_colour != 0
            || entry.key.mode_count != p.modes.size()) {
            continue;
        }

        PrewarmJob job{entry.key, p.vertex, p.fragment, p.layout, PrewarmPart::Whole};

        job.key.program = p.serial;
        entry.age = 0;

        // A kept program's pipeline, made whole before.
        if (const VkPipeline* made = g->pipelines.find(job.key, hash_key(job.key));
            made != nullptr && !g->libraries.linked.contains(*made)) {
            continue;
        }

        w.queue.push_back(job);
    }
}

// Queues again a kept program's pipelines still linked from parts, whose whole ones were queued
// when its last owner was deleted, as link_pipeline queued them, unless queued since `queued`.
// Called with the queue's lock held.
void queue_linked_again(const Program& p, PipelinePrewarm& w, std::size_t queued) {
    // Each pipeline made so far.
    for (const auto& [key, pipeline] : g->pipelines) {
        // Another program's, one made whole, or one of the clamped stage, never made ahead.
        if (key.program != p.serial || !g->libraries.linked.contains(pipeline)
            || key.clamp_colour != 0) {
            continue;
        }

        const bool again = std::any_of(
            w.queue.begin() + static_cast<std::ptrdiff_t>(queued),
            w.queue.end(),
            [&key](const PrewarmJob& job) {
                return job.part == PrewarmPart::Whole && same_key(job.key, key);
            }
        );

        // Queue the whole pipeline unless it is queued already.
        if (!again) {
            w.queue.push_back({key, p.vertex, p.fragment, p.layout, PrewarmPart::Whole});
        }
    }
}

}  // namespace

void prewarm_program(Program& p) {
    const bool graphics = p.linked && p.vertex != VK_NULL_HANDLE && p.fragment != VK_NULL_HANDLE;

    p.identity = graphics ? pipeline_identity(p) : 0;

    // A compute program has no graphics pipelines; off, nothing is made ahead.
    if (p.identity == 0 || !prewarm_enabled()) {
        return;
    }

    PipelinePrewarm& w = g->prewarm;
    const std::lock_guard lock(w.mutex);
    const std::size_t queued = w.queue.size();

    // The program's two shader parts, so that a pipeline first needed mid-frame is only linked.
    // A program linked from kept objects has them already (vk-program-keep).
    if (libraries_enabled() && p.modes.empty()) {
        queue_program_parts(p, w);
    }

    queue_manifest_keys(p, w);
    queue_linked_again(p, w, queued);

    // Nothing of this program to make ahead.
    if (w.queue.size() == queued) {
        return;
    }

    start_workers(w);
    w.changed.notify_all();
}

void prewarm_forget(std::uint64_t serial, bool keep) {
    PipelinePrewarm& w = g->prewarm;
    std::unique_lock lock(w.mutex);

    std::erase_if(w.queue, [serial](const PrewarmJob& job) { return job.key.program == serial; });

    // The program's modules must outlive the jobs that use them.
    w.changed.wait(lock, [&w, serial] {
        return std::ranges::none_of(w.making, [serial](const auto& job) {
            return job.first.program == serial;
        });
    });

    // A kept program's pipelines and parts stay with its objects (vk-program-keep).
    if (keep) {
        take_ready(w);
        return;
    }

    // What was made for it and never drawn with: no command buffer holds it.
    std::erase_if(w.ready, [serial](const PrewarmDone& done) {
        // Another program's pipeline stays.
        if (done.key.program != serial) {
            return false;
        }

        vkDestroyPipeline(g->device, done.pipeline, nullptr);
        return true;
    });
}

void stop_pipeline_prewarm() {
    PipelinePrewarm& w = g->prewarm;

    // The workers stop after the jobs they are making, if any.
    {
        const std::lock_guard lock(w.mutex);
        w.stop = true;
        w.queue.clear();
        w.changed.notify_all();
    }

    w.workers.clear();

    // Made, never drawn with.
    for (const PrewarmDone& done : w.ready) {
        vkDestroyPipeline(g->device, done.pipeline, nullptr);
    }

    w.ready.clear();

    // A run that made pipelines ahead says how many.
    if (w.made != 0) {
        log::info("vulkan: {} pipelines and parts made ahead on the pre-warm workers", w.made);
    }

    // And a run that linked pipelines from parts, how many and how many were made whole after.
    if (g->libraries.links != 0) {
        log::info(
            "vulkan: {} pipelines linked from parts at their first draw, {} made whole since",
            g->libraries.links,
            g->libraries.replacements
        );
    }
}

void collect_prewarm() {
    // Off, or nothing made: nothing to take.
    if (!g->prewarm.started) {
        return;
    }

    PipelinePrewarm& w = g->prewarm;
    const std::unique_lock lock(w.mutex, std::try_to_lock);

    // A worker holds the lock a moment: taken at the next frame.
    if (lock.owns_lock()) {
        take_ready(w);
    }
}

void release_program_libraries(std::uint64_t serial) {
    // The shader parts of the program; the others are any program's and stay.
    for (auto* table : {&g->libraries.pre_raster, &g->libraries.fragment}) {
        std::erase_if(*table, [serial](const auto& entry) {
            PipelineKey key;
            std::memcpy(&key, entry.first.data(), sizeof key);

            // Another program's.
            if (key.program != serial) {
                return false;
            }

            defer([part = entry.second] { vkDestroyPipeline(g->device, part, nullptr); });
            return true;
        });
    }
}

void rename_program_libraries(std::uint64_t from, std::uint64_t to) {
    // The shader parts name their program; the others are any program's.
    for (auto* table : {&g->libraries.pre_raster, &g->libraries.fragment}) {
        std::vector<std::pair<std::string, VkPipeline>> moved;

        // Each part of `from`, taken out under its old key.
        for (auto at = table->begin(); at != table->end();) {
            PipelineKey key;

            std::memcpy(&key, at->first.data(), sizeof key);

            // Another program's.
            if (key.program != from) {
                ++at;
                continue;
            }

            key.program = to;
            moved.emplace_back(key_bytes(key), at->second);
            at = table->erase(at);
        }

        // And put back under its new one.
        for (auto& part : moved) {
            table->emplace(std::move(part));
        }
    }
}

void destroy_pipeline_libraries() {
    PipelineLibraries& l = g->libraries;

    // Destroy every library part of every table.
    for (auto* table : {&l.vertex_input, &l.pre_raster, &l.fragment, &l.output}) {
        // Each entry of the table is one library part.
        for (const auto& [key, part] : *table) {
            vkDestroyPipeline(g->device, part, nullptr);
        }

        table->clear();
    }

    l.linked.clear();
}

void load_pipeline_manifest(const std::filesystem::path& cache) {
    PipelineManifest& manifest = g->manifest;

    manifest.path.clear();

    // No cache file, so no manifest beside it; or the pre-warm is off.
    if (cache.empty() || !prewarm_enabled()) {
        return;
    }

    manifest.path = cache;
    manifest.path += ".manifest";
    const SavedManifest saved = read_pipeline_manifest(manifest.path, sizeof(PipelineKey));

    // The first run: no manifest yet.
    if (saved.state == SavedCacheState::Missing) {
        return;
    }

    // A manifest of another build, or a damaged one: the next save replaces it.
    if (saved.state == SavedCacheState::Damaged) {
        log::warn(
            "vulkan: pipeline manifest {} is damaged or stale, dropped", manifest.path.string()
        );
        return;
    }

    // Each key, a run older, unless a key cannot be this device's.
    for (const ManifestEntry& entry : saved.entries) {
        ManifestKey key{};

        std::memcpy(&key.key, entry.key.data(), sizeof key.key);
        key.key.program = entry.program;
        key.age = entry.age + 1;
        std::string bytes = key_bytes(key.key);

        // Out of range for this device, or a repeat.
        if (!plausible_key(key.key) || manifest.index.contains(bytes)
            || manifest.keys.size() >= kManifestKeys) {
            continue;
        }

        manifest.index.emplace(std::move(bytes), manifest.keys.size());
        manifest.keys.push_back(key);
    }

    log::info(
        "vulkan: {} pipeline keys read from {}", manifest.keys.size(), manifest.path.string()
    );
}

std::vector<ManifestEntry> manifest_entries() {
    const PipelineManifest& manifest = g->manifest;
    std::vector<ManifestEntry> entries;

    // No file to keep, or the pre-warm is off and the manifest stays as it was.
    if (manifest.path.empty() || !prewarm_enabled()) {
        return entries;
    }

    entries.reserve(manifest.keys.size());

    // Each key some run made or used in the last kManifestMaxAge runs.
    for (const ManifestKey& key : manifest.keys) {
        // A program not built for that long: its shaders changed, or its level is gone.
        if (key.age > kManifestMaxAge) {
            continue;
        }

        const auto* bytes = reinterpret_cast<const char*>(&key.key);

        entries.push_back(
            {key.key.program, key.age, std::vector<char>(bytes, bytes + sizeof key.key)}
        );
    }

    return entries;
}

void write_manifest(const std::filesystem::path& path, std::span<const ManifestEntry> entries) {
    std::string error;

    // Saved like the cache: whole, through a file of its own.
    if (!path.empty() && !entries.empty()
        && !write_pipeline_manifest(path, entries, sizeof(PipelineKey), error)) {
        log::warn("vulkan: could not save the pipeline manifest: {}", error);
    }
}

void save_pipeline_manifest() {
    write_manifest(g->manifest.path, manifest_entries());
}

bool fixed_state_dynamic() {
    // Linked pipelines take it as dynamic state too, so that a program's shader parts are few.
    return g->extended_dynamic_state
           && (renderer::render_opt::enabled(renderer::render_opt::Opt::VkExtendedDynamicState)
               || libraries_enabled());
}

namespace {

// Returns the cull mode of GL's cull state.
VkCullModeFlagBits cull_mode(const State& s) {
    // No culling, else the face GL culls.
    if (!s.cull) {
        return VK_CULL_MODE_NONE;
    }

    // Each face GL names.
    switch (s.cull_face) {
        case GL_FRONT:
            return VK_CULL_MODE_FRONT_BIT;
        case GL_FRONT_AND_BACK:
            return VK_CULL_MODE_FRONT_AND_BACK;
        default:
            return VK_CULL_MODE_BACK_BIT;
    }
}

}  // namespace

FixedState fixed_state(const Target& t) {
    const State& s = g->state;
    FixedState f{};

    f.cull = cull_mode(s);
    // The same rows as OpenGL's, counted from the other side: what GL calls counter-clockwise,
    // Vulkan's sign of the area calls clockwise.
    f.front = s.front_face == GL_CCW ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;

    // No depth attachment: no depth or stencil test.
    if (t.depth == nullptr) {
        return f;
    }

    // GL writes depth only while it tests it.
    f.depth_test = s.depth_test ? 1 : 0;
    f.depth_write = s.depth_test && s.depth_mask ? 1 : 0;
    f.depth_func = s.depth_test ? compare_op(s.depth_func) : 0;

    // The stencil test, where the target has stencil.
    if (s.stencil_test && has_stencil(t.depth->format)) {
        f.stencil = 1;
        f.stencil_func = compare_op(s.stencil_func);
        f.front_ops[0] = stencil_op(s.stencil_front.sfail);
        f.front_ops[1] = stencil_op(s.stencil_front.dppass);
        f.front_ops[2] = stencil_op(s.stencil_front.dpfail);
        f.back_ops[0] = stencil_op(s.stencil_back.sfail);
        f.back_ops[1] = stencil_op(s.stencil_back.dppass);
        f.back_ops[2] = stencil_op(s.stencil_back.dpfail);
    }

    return f;
}

namespace {

// Gives every marked feature its exact value, including modes with more than four observed values.
// Hot path: writes invalidate the cached values, so repeated draws share the same key data.
void key_modes(Program& p, PipelineKey& k) {
    // Integer writes invalidate this snapshot; no mode can fall back to a dynamic uniform.
    if (p.key_modes_stale) {
        p.key_modes_stale = false;
        p.key_modes.fill(0);
        p.key_mode_count = static_cast<std::uint32_t>(p.modes.size());

        // CPU-only mode slots hold GL's initial zero or the latest glUniform value.
        for (std::size_t n = 0; n < p.modes.size(); ++n) {
            std::memcpy(
                &p.key_modes[n], p.uniforms.data() + p.modes[n].offset, sizeof(std::int32_t)
            );
        }
    }

    k.mode_count = p.key_mode_count;
    std::memcpy(k.mode, p.key_modes.data(), sizeof k.mode);
}

// Returns the pipeline of key `k` (whose hash_key is `hash`) made before, or null: found by its
// hash and a compare of the whole key (vk-draw-cache), or by its bytes as a string, which
// allocates for every draw (the reference path).
VkPipeline find_pipeline(const PipelineKey& k, std::uint64_t hash) {
    // With vk-draw-cache, look the key up by hash; otherwise by its bytes.
    if (renderer::render_opt::enabled(renderer::render_opt::Opt::VkDrawCache)) {
        const VkPipeline* made = g->pipelines.find(k, hash);

        return made != nullptr ? *made : VK_NULL_HANDLE;
    }

    const VkPipeline* made =
        g->pipelines.find_reference(std::string(reinterpret_cast<const char*>(&k), sizeof k));

    return made != nullptr ? *made : VK_NULL_HANDLE;
}

// Returns the fragment stage of key `k` of program `p`: into a float frame that stands in for an
// 8-bit one, the stage that clamps its colour.
VkShaderModule fragment_stage(Program& p, const PipelineKey& k) {
    // A key that clamps its colour uses the program's clamped fragment stage if it has one.
    if (k.clamp_colour != 0) {
        // Without a clamped stage the program's own fragment stage is used.
        if (const VkShaderModule clamped = clamped_fragment(p); clamped != VK_NULL_HANDLE) {
            return clamped;
        }
    }

    return p.fragment;
}

// Obtains the exact pipeline, using a warmed pipeline, library parts or a new direct compile.
VkPipeline make_pipeline(Program& p, const PipelineKey& k, std::uint64_t hash) {
    // A queued exact variant is taken from its worker rather than compiled twice on two threads.
    const bool link = libraries_enabled();

    // A pipeline a prewarm worker already made is used as it is.
    if (const std::optional<VkPipeline> warmed = prewarm_take(k, hash)) {
        return *warmed;
    }

    const VkShaderModule fragment = fragment_stage(p, k);

    // Linked from parts at once, and made whole on a worker later (vk-pipeline-library): what
    // would be a compile of the whole pipeline here, in the middle of a frame.
    if (link) {
        // A pipeline that cannot be linked from parts falls through to a whole compile.
        if (const VkPipeline linked = link_pipeline(p, k, fragment); linked != VK_NULL_HANDLE) {
            record_manifest_key(p, k);
            g->pipelines.insert(k, hash, linked);
            return linked;
        }
    }

    const VkPipeline pipeline = create_graphics_pipeline(k, p.vertex, fragment, p.layout);

    ++g->measures.pipelines;
    count_pipeline();
    record_manifest_key(p, k);
    g->pipelines.insert(k, hash, pipeline);

    return pipeline;
}

// Fills the blend state, colour mask and format of key `k` for the colour target `colour`; the
// blend factors and equation only when blending is on.
void key_colour(const Image& colour, PipelineKey& k) {
    const State& s = g->state;

    k.blend = s.blend ? 1 : 0;

    // Blend factors and equations count only when blending is on.
    if (s.blend) {
        k.src_rgb = blend_factor(s.blend_src_rgb);
        k.dst_rgb = blend_factor(s.blend_dst_rgb);
        k.src_a = blend_factor(s.blend_src_a);
        k.dst_a = blend_factor(s.blend_dst_a);
        k.equation = blend_op(s.blend_equation);
    }

    k.colour_mask = (s.colour_mask[0] ? 1u : 0u) | (s.colour_mask[1] ? 2u : 0u)
                    | (s.colour_mask[2] ? 4u : 0u) | (s.colour_mask[3] ? 8u : 0u);
    k.colour_format = colour.format;
    k.clamp_colour = colour.clamp_writes ? 1 : 0;
}

}  // namespace

VkPipeline pipeline_for(
    Program& p, GLenum mode, const Target& t, const Input* inputs, std::uint32_t count
) {
    const profiling::Zone trace("Vulkan pipeline");

    const State& s = g->state;
    PipelineKey k;

    std::memset(&k, 0, sizeof k);
    k.program = p.serial;
    k.topology = static_cast<std::uint32_t>(topology_of(mode));
    const bool strip =
        mode == GL_LINE_STRIP || mode == GL_TRIANGLE_STRIP || mode == GL_TRIANGLE_FAN;
    k.restart = s.primitive_restart && strip ? 1 : 0;
    k.polygon = s.polygon_mode == GL_LINE && g->features.fillModeNonSolid ? 1 : 0;
    k.depth_mode = (s.depth_clamp && g->features.depthClamp ? kDepthClamp : 0)
                   | (s.clip_zero_to_one ? kClipZeroToOne : 0);
    k.dynamic_fixed = fixed_state_dynamic() ? 1 : 0;

    // Baked into the pipeline, unless the draw records it as dynamic state (R-11).
    if (k.dynamic_fixed == 0) {
        k.fixed = fixed_state(t);
    }

    // Blend state and colour format belong to the key only when there is a colour target.
    if (t.colour != nullptr) {
        key_colour(*t.colour, k);
    }

    // The depth format belongs to the key only when there is a depth target.
    if (t.depth != nullptr) {
        k.depth_format = t.depth->format;
    }

    k.samples = t.samples;
    k.inputs = count;
    k.viewports = static_cast<std::uint32_t>(std::max<std::size_t>(1, g->indexed_viewports.size()));
    std::memcpy(k.input, inputs, sizeof(Input) * count);
    key_modes(p, k);
    // Repeated draws bypass hashing only when every baked graphics field matches
    // (vk-last-pipeline); off, every draw looks its key up in the table.
    const std::string_view bytes(reinterpret_cast<const char*>(&k), sizeof k);

    // The same key as the program's last draw reuses its pipeline.
    if (p.last_pipeline != VK_NULL_HANDLE && bytes == p.last_pipeline_key
        && renderer::render_opt::enabled(renderer::render_opt::Opt::VkLastPipeline)) {
        return p.last_pipeline;
    }

    const std::uint64_t hash = hash_key(k);

    // A key made before.
    if (const VkPipeline made = find_pipeline(k, hash); made != VK_NULL_HANDLE) {
        return remember_pipeline(p, bytes, made);
    }

    // The first unseen variant is compiled here; the manifest prewarms it on later runs.
    if (k.mode_count != 0) {
        ++g->submission.mode_pipelines;
    }

    return remember_pipeline(p, bytes, make_pipeline(p, k, hash));
}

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

    // Array images have independent GL bindings even when they share a texture unit with 2D data.
    if (uniform.kind == SamplerKind::Texture2DArray) {
        return g->textures.find(state.unit_array[static_cast<std::size_t>(unit)]);
    }

    return g->textures.find(state.unit_2d[static_cast<std::size_t>(unit)]);
}

namespace {

// Returns the slot of g->dummy_views that stands in for an absent texel buffer of the sampler
// type `gl_type`: one of the shader's numeric type.
std::size_t buffer_fallback_slot(std::uint32_t gl_type) {
    // Unsigned and signed integer samplers have their own; any other reads floats.
    if (gl_type == kGlUnsignedSamplerBuffer) {
        return 0;
    }

    // A signed integer sampler.
    if (gl_type == kGlIntSamplerBuffer) {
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
    const auto fallback = g->dummy_views[buffer_fallback_slot(u.gl_type)];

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
    if (params.min != GL_NEAREST && params.min != GL_LINEAR && !integer) {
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

    // Look the image up in the unit's cache of the last image resolved.
    if ((reuse_image || profile) && image->serial != 0) {
        lookup = &g->scratch.sampled_images[static_cast<std::size_t>(unit)];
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

    // Keep this result for the next lookup on the unit.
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

    // Each uniform block at its GL binding point.
    for (std::size_t i = 0; i < c.blocks.size(); ++i) {
        blocks.push_back(block_buffer(p.block_bindings[i], c.blocks[i].size));
    }

    // Each storage block, or the dummy buffer when its binding names no buffer.
    if (!storage.empty()) {
        blocks.insert(blocks.end(), storage.begin(), storage.end());
    }

    // Storage blocks after the ones given come from their GL binding, or the dummy buffer.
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

// The blocks the reference path binds for program `p`: each uniform block at its GL binding point,
// then `storage`, then the storage blocks after the ones given from their GL binding, or the dummy
// buffer.
std::vector<BufferRef> reference_blocks(const Program& p, std::span<const BufferRef> storage) {
    const CompiledProgram& c = p.compiled;
    std::vector<BufferRef> blocks;

    blocks.reserve(c.blocks.size());

    // Each uniform block at its GL binding point.
    for (std::size_t i = 0; i < c.blocks.size(); ++i) {
        blocks.push_back(block_buffer(p.block_bindings[i], c.blocks[i].size));
    }

    blocks.insert(blocks.end(), storage.begin(), storage.end());

    // Storage blocks after the ones given come from their GL binding, or the dummy buffer.
    for (const auto& block : std::span(c.storage).subspan(storage.size())) {
        auto* b = block.binding >= 0 && block.binding < kUniformBindings
                      ? g->buffers.find(g->state.storage_bindings[block.binding])
                      : nullptr;
        blocks.push_back(b ? resolve(*b) : dummy_buffer_ref());
    }

    return blocks;
}

// The reference path's key of a set: the default uniforms' buffer and offset, each block's
// buffer, offset and size, and each sampler's view, sampler and texel view.
std::vector<std::uint64_t> reference_key(
    const Program& p, std::span<const BufferRef> blocks, std::span<const Sampled> samplers
) {
    std::vector<std::uint64_t> key;

    key.reserve(4 + blocks.size() * 3 + samplers.size() * 3);
    key.push_back(reinterpret_cast<std::uint64_t>(p.uniforms_buffer));
    key.push_back(p.dynamic_uniforms ? 0 : p.uniforms_offset);

    // Each block's buffer, offset and size go into the key.
    for (const BufferRef& b : blocks) {
        key.push_back(reinterpret_cast<std::uint64_t>(b.buffer));
        key.push_back(b.offset);
        key.push_back(b.size);
    }

    // Each sampler's view, sampler and texel view go into the key.
    for (const Sampled& s : samplers) {
        key.push_back(reinterpret_cast<std::uint64_t>(s.view));
        key.push_back(reinterpret_cast<std::uint64_t>(s.sampler));
        key.push_back(reinterpret_cast<std::uint64_t>(s.texels));
    }

    return key;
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
    const std::vector<BufferRef> blocks = reference_blocks(p, storage);
    std::vector<std::uint64_t> key = reference_key(p, blocks, samplers);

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
// or none. A set naming only such buffers can be kept; a GL buffer's may be deleted and its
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
// names a resource that may die and give its handle to another (a GL buffer, a texture buffer):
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
        // A GL buffer: not kept.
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

void record_prepared_dispatch(const PreparedDispatch& packet) {
    NativeCommandEncoder{frame().main}
        .bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, packet.pipeline);
    count_command(Command::BindPipeline);
    const auto dynamic_offset = packet.uniform_offset;

    NativeCommandEncoder{frame().main}.bind_descriptor_sets(
        VK_PIPELINE_BIND_POINT_COMPUTE,
        packet.layout,
        0,
        1,
        &packet.descriptors,
        packet.dynamic_uniforms ? 1u : 0u,
        packet.dynamic_uniforms ? &dynamic_offset : nullptr
    );
    count_command(Command::BindDescriptors);
    record_pipeline_command(frame().main, packet.command);
    count_command(Command::Dispatch);
    note_buffer_write();  // its storage blocks
    g->bound_pipeline = VK_NULL_HANDLE;
}

namespace {

// Resolves each bound sampler of compute program `p` into the scratch's compute samplers, and
// returns them.
std::vector<Sampled>& compute_samplers(const Program& p) {
    auto& samplers = g->scratch.compute_samplers;

    samplers.clear();
    const bool metadata_only = compute_metadata_only();

    // Resolve each bound sampler of the program.
    for (std::size_t i = 0; i < p.compiled.uniforms.size(); ++i) {
        const auto& u = p.compiled.uniforms[i];

        // Samplers with no binding are not used by the shader.
        if (!u.sampler || u.binding < 0) {
            continue;
        }

        auto sm = sampled(p, i, metadata_only);

        validate_compute_sampler(sm);
        samplers.push_back(sm);
    }

    return samplers;
}

// Fills `storage` with the buffers of compute program `p`'s storage blocks, each read at its GL
// binding (or the dummy buffer), checked, and turned into the binding the dispatch uses.
void compute_storage(const Program& p, std::array<BufferRef, kUniformBindings>& storage) {
    const std::size_t count = p.compiled.storage.size();

    // The storage bindings must fit the fixed array.
    if (count > storage.size()) {
        throw std::runtime_error("compute shader exceeds the storage binding limit");
    }

    // Each storage block reads the buffer at its GL binding.
    for (std::size_t index = 0; index < count; ++index) {
        const auto& block = p.compiled.storage[index];

        auto* bound = block.binding >= 0 && block.binding < kUniformBindings
                          ? g->buffers.find(g->state.storage_bindings[block.binding])
                          : nullptr;
        storage[index] = bound ? resolve(*bound) : dummy_buffer_ref();
    }

    validate_compute_outputs(std::span(storage).first(count));

    // Each storage binding is turned into the one the dispatch uses.
    for (std::size_t index = 0; index < count; ++index) {
        storage[index] = compute_storage_binding(p.compiled.storage[index], storage[index]);
    }
}

// Makes each image of `samplers` readable by the shader; with a collector the shared plan supplies
// the transitions after all dispatch bindings are frozen.
void prepare_compute_images(const std::vector<Sampled>& samplers, bool collecting) {
    // Each sampled image must be readable by the shader.
    for (const auto& sm : samplers) {
        // Texel buffer samplers have no image.
        if (!sm.image) {
            continue;
        }

        // The shared plan supplies transitions after all dispatch bindings are frozen.
        if (!collecting) {
            // The image moves to shader-read layout before the dispatch.
            if (!image_has_layout(*sm.image, sm.range, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)) {
                barrier(frame().main, *sm.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            }

            record_sampled_image_access(sm, renderer::graph::Stage::ComputeShader);
        }

        sm.image->touched = g->recording;
    }
}

}  // namespace

void OPENRAC_GLAPI dispatch_compute(GLuint x, GLuint y, GLuint z) {
    const auto& limits = g->properties.limits.maxComputeWorkGroupCount;

    // Reject oversized grids before recording an invalid dispatch for any enhanced pass.
    if (x > limits[0] || y > limits[1] || z > limits[2]) {
        fail(kGlInvalidValue);
        return;
    }

    const bool collecting = collecting_surface_chain();
    auto* p = g->programs.find(g->state.program);

    // A dispatch needs a linked compute program and a non-empty group count.
    if (!p || !p->linked || !p->compute_pipeline || !x || !y || !z) {
        return;
    }

    // A collector freezes dispatch packets for its compiled pass to record later.
    if (!collecting && !graph_pipeline_active()) {
        throw std::logic_error("compute dispatch requires an owning graph pass");
    }

    prepare_frame();
    end_rendering(PassEnd::Compute);
    const auto& samplers = compute_samplers(*p);
    std::array<BufferRef, kUniformBindings> storage;

    compute_storage(*p, storage);
    PreparedDispatch packet{
        p->compute_pipeline, p->layout, VK_NULL_HANDLE, 0, p->dynamic_uniforms, {{x, y, z}}
    };

    prepare_compute_images(samplers, collecting);

    packet.descriptors =
        descriptors(*p, samplers, std::span(storage).first(p->compiled.storage.size()));
    packet.uniform_offset = static_cast<std::uint32_t>(p->uniforms_offset);

    // Without a collector, preserve immediate native recording.
    if (!collect_surface_dispatch(packet)) {
        record_prepared_dispatch(packet);
    }
}

void OPENRAC_GLAPI memory_barrier(GLbitfield bits) {
    require_surface_execution();
    prepare_frame();
    end_rendering(PassEnd::Barrier);

    // GPU-generated geometry needs read/write ordering across repeated draws and subsequent
    // dispatches.
    if (bits & (GL_COMMAND_BARRIER_BIT | GL_VERTEX_ATTRIB_ARRAY_BARRIER_BIT)) {
        constexpr VkPipelineStageFlags kStages =
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT
            | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT
            | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
        constexpr VkAccessFlags kAccess = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT
                                          | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT
                                          | VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
        VkMemoryBarrier dependency{VK_STRUCTURE_TYPE_MEMORY_BARRIER};

        dependency.srcAccessMask = kAccess;
        dependency.dstAccessMask = kAccess;
        NativeCommandEncoder{frame().main}
            .pipeline_barrier(kStages, kStages, 0, 1, &dependency, 0, nullptr, 0, nullptr);
        count_barrier(kStages, kStages, "compute dependency");
        return;
    }

    // Shader writes (compute's, the only shaders that write) before every later use of what they
    // wrote: shader and uniform reads, vertices and indices, indirect arguments, copies (the R-08
    // table). The reference path: every stage.
    const bool tight = renderer::render_opt::enabled(renderer::render_opt::Opt::VkTightSync);

    const VkPipelineStageFlags shaders = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT
                                         | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                                         | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    const VkPipelineStageFlags source = tight ? shaders : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;

    const VkPipelineStageFlags destination = tight ? shaders | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT
                                                         | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT
                                                         | VK_PIPELINE_STAGE_TRANSFER_BIT
                                                   : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};

    b.srcAccessMask =
        VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
    b.dstAccessMask =
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_UNIFORM_READ_BIT;

    // The narrow form also names the reads the reference path's every-stage scope covered.
    if (tight) {
        b.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        b.dstAccessMask |= VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT
                           | VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
    }

    NativeCommandEncoder{frame().main}
        .pipeline_barrier(source, destination, 0, 1, &b, 0, nullptr, 0, nullptr);
    count_barrier(source, destination, "compute writes");
}

}  // namespace openrac::vkgl::detail

namespace openrac::vkgl {

void begin_pipeline_warmup(std::uint32_t frames) {
    // Nothing to warm up without a context.
    if (detail::g == nullptr) {
        return;
    }

    detail::g->warmup_end = detail::g->submission.frames_presented + frames;
}

std::uint64_t wait_for_pipeline_prewarm() {
    // Closed: no worker.
    if (detail::g == nullptr) {
        return 0;
    }

    detail::PipelinePrewarm& w = detail::g->prewarm;
    std::unique_lock lock(w.mutex);

    w.changed.wait(lock, [&w] { return w.queue.empty() && w.making.empty(); });

    return w.made;
}

bool pipeline_prewarm_busy() {
    // Closed: no worker.
    if (detail::g == nullptr) {
        return false;
    }

    detail::PipelinePrewarm& w = detail::g->prewarm;
    const std::lock_guard lock(w.mutex);

    return !w.queue.empty() || !w.making.empty();
}

void finish_pipelines(void (*pump_events)()) {
    // Closed: nothing made or kept.
    if (detail::g == nullptr) {
        return;
    }

    const auto start = detail::Clock::now();
    auto& prewarm = detail::g->prewarm;
    std::unique_lock lock(prewarm.mutex);
    const auto before = prewarm.made;

    const auto finished = [&] {
        return prewarm.queue.empty() && prewarm.making.empty();
    };

    // With an event pump, wait in short steps and pump events between them.
    if (pump_events != nullptr) {
        using namespace std::chrono_literals;

        // Wake every 50 ms to pump events until the queue is empty and no worker is making.
        while (!prewarm.changed.wait_for(lock, 50ms, finished)) {
            lock.unlock();
            pump_events();
            lock.lock();
        }
    } else {
        prewarm.changed.wait(lock, finished);
    }

    prewarm.level_loaded = true;
    const auto made = prewarm.made - before;

    lock.unlock();

    // Said with the time it took, which the loading screen covered.
    if (made != 0) {
        log::info(
            "vulkan: {} pipelines and parts made at the level's load in {:.0f} ms",
            made,
            detail::seconds_since(start) * 1000.0
        );
    }

    detail::save_pipeline_caches_soon(true);
}

}  // namespace openrac::vkgl
