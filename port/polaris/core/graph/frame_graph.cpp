// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Frame-graph imports and canonical allocation identities; compilation lives in compile.cpp.
#include "polaris/core/graph/frame_graph.h"

#include <algorithm>
#include <atomic>
#include <limits>
#include <tuple>
#include <utility>

#include "polaris/core/graph/graph_internal.h"

namespace openrac::renderer::graph {
namespace {
std::uint64_t next_owner() {
    static std::atomic<std::uint64_t> next{1};

    return next.fetch_add(1, std::memory_order_relaxed);
}

// Rejects empty or contradictory external state before any pass declarations are compiled.
bool valid_initial(State state, bool defined, bool image) {
    // Invalid enum values must not reach diagnostic lookup tables or an executor.
    if (static_cast<unsigned>(state.layout) > static_cast<unsigned>(Layout::Present)) {
        return false;
    }

    // Undefined layout discards image contents at the API boundary.
    if (defined && state.layout == Layout::Undefined) {
        return false;
    }

    // A prior access needs an execution scope, and an empty scope cannot perform memory access.
    if ((state.stages == Stage::None) != (state.access == Access::None)) {
        return false;
    }

    // Imports obey the same access contract as graph passes.
    if (state.access != Access::None && !detail::valid_state(state, image)) {
        return false;
    }

    return image ? state.layout != Layout::Buffer : state.layout == Layout::Buffer;
}

// Checks that each initial range fits the image, has a valid state and overlaps no other.
bool valid_initial_ranges(const ImageDesc& image) {
    // Each initial range must be valid alone and must not overlap an earlier one.
    for (std::size_t i = 0; i < image.initial_ranges.size(); ++i) {
        const auto& [range, contents] = image.initial_ranges[i];

        // A range outside the image, or with a state its aspects cannot take, is refused.
        if (!detail::valid_range(image, range)
            || !valid_initial(contents.state, contents.defined, true)
            || !detail::valid_aspects(contents.state.layout, range.aspects)) {
            return false;
        }

        // Two ranges that share an aspect, a mip and a layer would give one subresource two states.
        for (const auto& previous : std::span(image.initial_ranges).first(i)) {
            const auto& other = previous.range;

            // Ranges overlap when their aspects, mips and layers all intersect.
            if ((static_cast<unsigned>(other.aspects) & static_cast<unsigned>(range.aspects))
                && other.first_mip < range.first_mip + range.mip_count
                && range.first_mip < other.first_mip + other.mip_count
                && other.first_layer < range.first_layer + range.layer_count
                && range.first_layer < other.first_layer + other.layer_count) {
                return false;
            }
        }
    }

    return true;
}

}  // namespace

// Coalesces exact allocation aliases, rejecting incompatible descriptions or resource types.
template <typename Handle, typename Description>
Result<Handle> Graph::import_resource(std::string_view name, const Description& description) {
    const auto entry = std::ranges::lower_bound(
        m_resource_lookup,
        std::tie(description.key.identity, description.key.generation),
        {},
        [](const ResourceIndex& resource) {
            return std::tie(resource.key.identity, resource.key.generation);
        }
    );

    // All views of one live allocation must share metadata and initial state.
    if (entry != m_resource_lookup.end() && entry->key == description.key) {
        const auto* existing = std::get_if<Description>(&m_resources[entry->index].description);

        // Conflicting aliases would create two incompatible histories for the same memory.
        if (!existing || *existing != description) {
            return unexpected(Error{std::string("inconsistent alias import: ").append(name)});
        }

        return Handle{entry->index, m_owner};
    }

    // Public handles must represent every canonical resource index.
    const auto count = m_resource_lookup.size();

    // Every index must stay below the largest unsigned value.
    if (count >= std::numeric_limits<unsigned>::max()) {
        return unexpected(Error{"frame graph has too many resources"});
    }

    // A new slot is added at the end; a slot kept from an earlier clear is reused.
    if (count == m_resources.size()) {
        // The label may refer to a resource in this vector.
        m_resources.push_back({std::string(name), description, {}, {}});
    } else {
        auto& resource = m_resources[count];

        resource.name.assign(name);
        resource.description = description;
    }

    const auto index = static_cast<unsigned>(count);

    m_resource_lookup.insert(entry, {description.key, index});

    return Handle{index, m_owner};
}

Graph::Graph(Graph&& other) noexcept
    : m_resources(std::move(other.m_resources)),
      m_resource_lookup(std::move(other.m_resource_lookup)),
      m_passes(std::move(other.m_passes)),
      m_spare_passes(std::move(other.m_spare_passes)),
      m_owner(std::exchange(other.m_owner, 0)) {
    other.m_resource_lookup.clear();
}

Graph& Graph::operator=(Graph&& other) noexcept {
    // Moving onto itself would empty the graph.
    if (this != &other) {
        m_resources = std::move(other.m_resources);
        m_resource_lookup = std::move(other.m_resource_lookup);
        other.m_resource_lookup.clear();
        m_passes = std::move(other.m_passes);
        m_spare_passes = std::move(other.m_spare_passes);
        m_owner = std::exchange(other.m_owner, 0);
    }

    return *this;
}

Result<ImageHandle> Graph::import_image(std::string_view name, const ImageDesc& description) {
    const unsigned aspects = static_cast<unsigned>(description.aspects);
    const bool depth_stencil = aspects != 0 && (aspects & ~6u) == 0;
    // The three normalised aspect slots must fit in one unsigned 64-bit interval.
    const auto cells = std::uint64_t{description.mips} * description.layers;

    // Reject invalid dimensions and aspect combinations before normalising subresources.
    if (name.empty() || description.key.identity == 0 || !description.mips || !description.layers
        || cells > std::numeric_limits<std::uint64_t>::max() / 3 || (aspects != 1 && !depth_stencil)
        || !valid_initial(description.initial, description.defined, true)
        || !detail::valid_aspects(description.initial.layout, description.aspects)
        || !valid_initial_ranges(description)) {
        return unexpected(Error{std::string("invalid image import: ").append(name)});
    }

    // The first import gives the graph its owner id, which its handles carry.
    if (!m_owner) {
        m_owner = next_owner();
    }

    return import_resource<ImageHandle>(name, description);
}

Result<BufferHandle> Graph::import_buffer(std::string_view name, BufferDesc description) {
    // Empty allocations have no valid byte range or canonical resource identity.
    if (name.empty() || description.key.identity == 0 || description.size == 0
        || !valid_initial(description.initial, description.defined, false)) {
        return unexpected(Error{std::string("invalid buffer import: ").append(name)});
    }

    // The first import gives the graph its owner id, which its handles carry.
    if (!m_owner) {
        m_owner = next_owner();
    }

    return import_resource<BufferHandle>(name, description);
}

Result<void> Graph::validate_handles(const Pass& pass) const {
    // Each image handle must come from this graph and name one of its resources.
    for (const auto& use : pass.images) {
        // A handle from another graph, or past this graph's resources, is refused.
        if (!m_owner || use.image.owner != m_owner || use.image.index >= m_resource_lookup.size()) {
            return unexpected(
                Error{pass.name + ": image handle does not belong to this recording"}
            );
        }
    }

    // Each buffer handle must come from this graph and name one of its resources.
    for (const auto& use : pass.buffers) {
        // A handle from another graph, or past this graph's resources, is refused.
        if (!m_owner || use.buffer.owner != m_owner
            || use.buffer.index >= m_resource_lookup.size()) {
            return unexpected(
                Error{pass.name + ": buffer handle does not belong to this recording"}
            );
        }
    }

    return {};
}

Result<void> ResourceRemap::apply(Pass& pass) const {
    // Move each image handle onto the destination graph.
    for (auto& use : pass.images) {
        // A handle the remap does not cover is refused.
        if (!rebind(use.image)) {
            return unexpected(
                Error{pass.name + ": cannot remap image handle from another recording"}
            );
        }
    }

    // Move each buffer handle onto the destination graph.
    for (auto& use : pass.buffers) {
        // A handle the remap does not cover is refused.
        if (!rebind(use.buffer)) {
            return unexpected(
                Error{pass.name + ": cannot remap buffer handle from another recording"}
            );
        }
    }

    return {};
}

bool Resource::same_shape(const Resource& other) const {
    // Images match on key, mips, layers and aspects; buffers on key, size and kind.
    if (const auto* image = std::get_if<ImageDesc>(&description)) {
        const auto* next = std::get_if<ImageDesc>(&other.description);

        return next && image->key == next->key && image->mips == next->mips
               && image->layers == next->layers && image->aspects == next->aspects;
    }

    const auto& buffer = std::get<BufferDesc>(description);
    const auto* next = std::get_if<BufferDesc>(&other.description);

    return next && buffer.key == next->key && buffer.size == next->size
           && buffer.kind == next->kind;
}

Pass shader_read_export(std::string name, const Pass& source, Stage stages) {
    Pass result{std::move(name)};

    shader_read_export(result, source, stages);
    return result;
}

void shader_read_export(Pass& result, const Pass& source, Stage stages) {
    result.kind = PassKind::Export;
    result.execution = Stage::None;
    result.cull_if_unused = false;
    result.separate = false;
    result.compute_metadata_only = false;
    result.compute_indexed_storage = false;
    result.images = source.images;
    result.buffers = source.buffers;

    // Attachment operations belong to the producer, never to its later sampling contract.
    for (auto& image : result.images) {
        image.state = {stages, Access::Read, Layout::Sampled};
        image.load = Load::None;
        image.store = Store::Preserve;
        image.partial_write = false;
        image.continuation = false;
    }

    // Read-only exports retain disjoint ranges rather than synchronising unrelated bytes.
    for (auto& buffer : result.buffers) {
        buffer.state = {stages, Access::Read, Layout::Buffer};
    }
}

void Graph::add_pass(Pass pass) {
    m_passes.push_back(std::move(pass));
}

Pass Graph::make_pass(std::string_view name) {
    // Reuse a pass kept by clear() so its vectors keep their capacity.
    if (m_spare_passes.empty()) {
        return {std::string(name)};
    }

    auto& spare = m_spare_passes.back();

    spare.name.assign(name);
    auto pass = std::move(spare);

    m_spare_passes.pop_back();

    return pass;
}

void Graph::clear() noexcept {
    // Keep the old passes as spares, cleared, so the next frame reuses their storage.
    if (!m_passes.empty()) {
        m_spare_passes.clear();
        m_spare_passes.swap(m_passes);
        std::ranges::reverse(m_spare_passes);

        // Reset each spare to a plain work pass with no uses.
        for (auto& pass : m_spare_passes) {
            pass.images.clear();
            pass.buffers.clear();
            pass.kind = PassKind::Work;
            pass.execution = Stage::None;
            pass.cull_if_unused = false;
            pass.separate = false;
            pass.compute_metadata_only = false;
            pass.compute_indexed_storage = false;
        }
    }

    m_resource_lookup.clear();
    m_owner = 0;
}
}  // namespace openrac::renderer::graph
