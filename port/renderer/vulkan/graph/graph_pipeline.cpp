// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Validates scoped pipeline bindings and lowers graph draw and dispatch packets.
#include "renderer/vulkan/graph/graph_pipeline.h"

#include <algorithm>
#include <atomic>
#include <functional>
#include <stdexcept>

#include "renderer/settings/render_opt.h"
#include "renderer/vulkan/graph/graph_barriers.h"
#include "renderer/vulkan/graph/graph_execution_internal.h"
#include "renderer/vulkan/graph/graph_immediate_work.h"

namespace openrac::vkgl::detail {
namespace {
namespace graph = renderer::graph;
constexpr graph::State kMaterialRead{
    graph::Stage::FragmentShader, graph::Access::Read, graph::Layout::Sampled
};

// The last draw check that passed. A scope's declaration never changes, so a draw with the same
// target and attachment use passes again without walking the declaration.
struct DrawCheck {
    std::uint64_t scope = 0;
    const Image* colour = nullptr;
    const Image* depth = nullptr;
    VkImage colour_image = VK_NULL_HANDLE;
    VkImage depth_image = VK_NULL_HANDLE;
    unsigned uses = 0;
    bool operator==(const DrawCheck&) const = default;
};

// What this thread's open scopes are, and the last draw check that passed on it.
struct ThreadState {
    const GraphPipelineScope* active_pass = nullptr;
    const ComputeBindingScope* preparing_compute = nullptr;
    DrawCheck last_draw_check;
};

// Returns this thread's scopes.
ThreadState& thread_state() {
    thread_local ThreadState state;

    return state;
}

// Returns the next material scope; images can keep their cached declaration across a
// graphics-owner handoff.
std::atomic<std::uint64_t>& next_material_scope() {
    static std::atomic<std::uint64_t> next{1};

    return next;
}

const graph::Pass* compute_pass() {
    const ThreadState& state = thread_state();

    // A compute binding being prepared comes before the open pass.
    if (state.preparing_compute != nullptr) {
        return &state.preparing_compute->pass;
    }

    return state.active_pass != nullptr ? &state.active_pass->pass : nullptr;
}

std::span<const GraphBinding> compute_bindings() {
    const ThreadState& state = thread_state();

    return state.preparing_compute != nullptr ? state.preparing_compute->bindings
                                              : state.active_pass->bindings;
}

bool covers(graph::State declared, graph::State required) {
    return declared.layout == required.layout
           && (static_cast<unsigned>(required.stages) & ~static_cast<unsigned>(declared.stages))
                  == 0
           && (static_cast<unsigned>(required.access) & ~static_cast<unsigned>(declared.access))
                  == 0;
}

bool covers(graph::ImageRange declared, graph::ImageRange required) {
    return (static_cast<unsigned>(required.aspects) & ~static_cast<unsigned>(declared.aspects)) == 0
           && required.first_mip >= declared.first_mip
           && required.first_mip - declared.first_mip <= declared.mip_count
           && required.mip_count <= declared.mip_count - (required.first_mip - declared.first_mip)
           && required.first_layer >= declared.first_layer
           && required.first_layer - declared.first_layer <= declared.layer_count
           && required.layer_count
                  <= declared.layer_count - (required.first_layer - declared.first_layer);
}

bool material_read_declared(const Sampled& sample) {
    // No image, or the dummy image, needs no declaration.
    if (!sample.image || sample.image == g->dummy_image.get()) {
        return true;
    }

    // Outside a graph pass nothing is declared.
    if (!thread_state().active_pass) {
        return false;
    }

    auto& image = *sample.image;

    // The image was already checked for this pass and covers the range.
    if (image.material_scope == thread_state().active_pass->material_scope
        && covers(image.material_range, sample.range)) {
        return true;
    }

    // Find a declared material read of this image that covers the range.
    for (const auto& use : thread_state().active_pass->pass.images) {
        // A match is remembered on the image, so the next sample of it is quick.
        if (thread_state().active_pass->bindings[use.image.index].image.get() == &image
            && covers(use.range, sample.range) && covers(use.state, kMaterialRead)) {
            image.material_scope = thread_state().active_pass->material_scope;
            image.material_range = use.range;
            return true;
        }
    }

    return false;
}

// Constrains native indirect reads to the pass's declared allocation and byte range.
void validate_indirect_arguments(
    const GraphPipelineScope& scope,
    const graph::DrawIndexedIndirect& args,
    VkBuffer indirect,
    std::optional<graph::BufferRange> generated_arguments
) {
    // The argument declaration constrains both the allocation and byte range.
    bool matches = false;
    constexpr std::uint64_t kArgumentSize = sizeof(VkDrawIndexedIndirectCommand);

    const auto bytes =
        args.count == 0 ? 0 : std::uint64_t{args.count - 1} * args.stride + kArgumentSize;

    // The frame-slot culling graph exports this exact range on the upload stream.
    if (generated_arguments && args.offset >= generated_arguments->offset) {
        const auto offset = args.offset - generated_arguments->offset;

        // Arguments the culling graph wrote for this frame are declared by that graph.
        if (offset <= generated_arguments->size && bytes <= generated_arguments->size - offset) {
            return;
        }
    }

    // Look for a declared indirect read of this buffer that covers the arguments.
    for (const auto& use : scope.pass.buffers) {
        // Only indirect argument reads count.
        if (!covers(
                use.state, {graph::Stage::DrawIndirect, graph::Access::Read, graph::Layout::Buffer}
            )) {
            continue;
        }

        const auto& binding = scope.bindings[use.buffer.index].buffer;

        // The arguments must lie inside the declared range of the bound buffer.
        if (indirect == binding.buffer && args.offset >= binding.offset) {
            const auto offset = args.offset - binding.offset;

            matches |= offset >= use.range.offset && offset - use.range.offset <= use.range.size
                       && bytes <= use.range.size - (offset - use.range.offset);
        }
    }

    // Indirect arguments outside every declared range are an error.
    if (!matches) {
        throw std::runtime_error(
            scope.pass.name + ": indirect arguments are outside their declared range"
        );
    }
}

bool attachment_access_allowed(const Image* image, graph::Aspect aspect, bool write) {
    // No image means no attachment to allow.
    if (!image) {
        return false;
    }

    // Inside a graph pass, the pass must declare this attachment use.
    if (thread_state().active_pass) {
        const bool colour = aspect == graph::Aspect::Colour;
        const auto stage = colour ? graph::Stage::ColourOutput : graph::Stage::DepthTests;

        // Look for a use of this image with the attachment layout, aspect, access and stage.
        for (const auto& use : thread_state().active_pass->pass.images) {
            const auto& bound = thread_state().active_pass->bindings[use.image.index].image;

            const bool layout =
                use.state.layout
                    == (colour ? graph::Layout::ColourAttachment : graph::Layout::DepthAttachment)
                || (!colour && !write && use.state.layout == graph::Layout::DepthReadOnly);
            const bool writable = use.state.access == graph::Access::Write
                                  || use.state.access == graph::Access::ReadWrite;

            // A write pass may read contents it cleared or produced earlier in the same pass.
            if (bound && bound->image == image->image && layout && covers(use.range, {aspect})
                && use.state.access != graph::Access::None && (!write || writable)
                && (static_cast<unsigned>(use.state.stages) & static_cast<unsigned>(stage)) != 0) {
                return true;
            }
        }
    }

    return false;
}

// Validate the operation's effective target, including accesses omitted from the declaration.
void validate_attachment_access(const Image* image, graph::Aspect aspect, bool write) {
    // No image, or an access the pass declares, passes the check.
    if (!image || attachment_access_allowed(image, aspect, write)) {
        return;
    }

    throw std::runtime_error(
        (thread_state().active_pass ? thread_state().active_pass->pass.name : "native work")
        + std::string{": attachment access is outside the owning graph pass declaration"}
    );
}
}  // namespace

bool graph_pipeline_active() {
    return thread_state().active_pass != nullptr;
}

bool graph_colour_write_allowed(const Target& target) {
    return attachment_access_allowed(target.colour, graph::Aspect::Colour, true);
}

bool graph_pipeline_records(VkCommandBuffer command) {
    return thread_state().active_pass
           && command
                  == (thread_state().active_pass->target != VK_NULL_HANDLE
                          ? thread_state().active_pass->target
                          : frame().main);
}

ComputeBindingScope::ComputeBindingScope(
    const graph::Pass& declaration, std::span<const GraphBinding> resources
)
    : pass(declaration),
      bindings(resources),
      m_previous(thread_state().preparing_compute) {
    thread_state().preparing_compute = this;
}

ComputeBindingScope::~ComputeBindingScope() {
    thread_state().preparing_compute = m_previous;
}

bool compute_metadata_only() {
    const auto* pass = compute_pass();

    return pass && pass->compute_metadata_only;
}

void validate_compute_sampler(const Sampled& sampled) {
    const auto* pass = compute_pass();

    // Outside a compute pass, or for the dummy image, there is nothing to check.
    if (!pass || !sampled.image || sampled.image == g->dummy_image.get()) {
        return;
    }

    const auto bindings = compute_bindings();

    constexpr graph::State kRequired{
        graph::Stage::ComputeShader, graph::Access::Read, graph::Layout::Sampled
    };
    const bool declared = std::ranges::any_of(pass->images, [&](const graph::ImageUse& use) {
        return use.image.index < bindings.size()
               && bindings[use.image.index].image.get() == sampled.image
               && covers(use.range, sampled.range) && covers(use.state, kRequired);
    });

    // A dispatch may sample only images its pass declares.
    if (!declared) {
        throw std::runtime_error(pass->name + ": dispatch samples an undeclared image or range");
    }
}

void validate_material_sampler(const Sampled& sample) {
    // A material sample must be declared by the active pass.
    if (!material_read_declared(sample)) {
        throw std::runtime_error(
            (thread_state().active_pass ? thread_state().active_pass->pass.name : "raster")
            + std::string{": bindless material samples an undeclared image or range"}
        );
    }

    // A material must not sample contents nothing has written.
    if (sample.image && sample.image != g->dummy_image.get()
        && !image_contents_defined(*sample.image, sample.range)) {
        throw std::runtime_error(
            thread_state().active_pass->pass.name + ": bindless material samples unwritten contents"
        );
    }
}

namespace {

// Whether a material sample still needs its read declared, its layout set or its contents written.
bool material_read_missing(const Sampled& sample) {
    return sample.image && sample.image != g->dummy_image.get()
           && (!material_read_declared(sample)
               || !image_has_layout(
                   *sample.image, sample.range, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
               )
               || !image_contents_defined(*sample.image, sample.range));
}

// Records that each real texture now belongs to raster scope `scope`.
void claim_material_scope(std::span<const Sampled> textures, std::uint64_t scope) {
    // Each real selection now belongs to the owning raster scope, even if a later
    // ordered draw selects the same texture before the bucket ends.
    for (const auto& sample : textures) {
        // The dummy image has no scope to record.
        if (sample.image && sample.image != g->dummy_image.get()) {
            sample.image->material_scope = scope;
            sample.image->material_range = sample.range;
        }
    }
}

}  // namespace

void GraphImmediateWork::prepare_material_reads(std::span<const Sampled> textures) {
    // Every material texture is declared and ready, so no extra pass is needed. Most classic
    // draws already declare the complete material set in the enclosing layer.
    if (std::ranges::none_of(textures, material_read_missing)) {
        return;
    }

    // The extra pass that prepares the reads needs a raster pass to belong to.
    if (!thread_state().active_pass) {
        throw std::logic_error("material preparation requires an owning raster pass");
    }

    const auto scope = thread_state().active_pass->material_scope;
    GraphExecution execution;
    auto pass = execution.make_pass("bindless material reads");

    pass.kind = graph::PassKind::Export;

    // Import each texture that is not ready into the export pass.
    for (const auto& sample : textures) {
        // Textures already declared and ready need nothing.
        if (!material_read_missing(sample)) {
            continue;
        }

        end_rendering_for(sample.image);
        auto owner = sample.image->owner.lock();

        // Only renderer-owned images can be imported into a graph.
        if (!owner) {
            throw std::logic_error("bindless material requires a renderer-owned image");
        }

        // This label is copied into each compiled plan. Keep it short enough for inline storage.
        const auto image =
            execution.m_recording->import_image("material image", std::move(owner), true);

        // An image that cannot be imported is an error.
        if (!image) {
            throw std::runtime_error(image.error().message);
        }

        pass.images.push_back({*image, sample.range, kMaterialRead});
    }

    execution.add_pass(std::move(pass));
    const auto result = execution.run();

    // A failed export pass is an error.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }

    claim_material_scope(textures, scope);
}

namespace {

constexpr graph::State kStorageRead{
    graph::Stage::ComputeShader, graph::Access::Read, graph::Layout::Buffer
};
constexpr graph::State kStorageWrite{
    graph::Stage::ComputeShader, graph::Access::Write, graph::Layout::Buffer
};

// A storage binding checked against the compute pass that declares it.
struct StorageCheck {
    const graph::Pass& pass;
    std::span<const GraphBinding> bindings;
    const ProgramBlock& block;
    BufferRef buffer;

    // Whether `use` declares this buffer with the access the block needs.
    [[nodiscard]] bool matches(const graph::BufferUse& use) const {
        // Not this buffer.
        if (use.buffer.index >= bindings.size()
            || bindings[use.buffer.index].buffer.buffer != buffer.buffer) {
            return false;
        }

        // A read-only block needs a read; another a write, or a read where the pass indexes.
        if (block.read_only) {
            return covers(use.state, kStorageRead);
        }

        return covers(use.state, kStorageWrite)
               || (pass.compute_indexed_storage && covers(use.state, kStorageRead));
    }
};

// The extent of the declared ranges that match a binding.
struct StorageExtent {
    VkDeviceSize first = 0;
    VkDeviceSize end = 0;
    unsigned intervals = 0;
    bool writable = false;
};

// Returns the extent of the ranges of `check`'s pass that match its binding; each must lie in it.
StorageExtent storage_extent(const StorageCheck& check) {
    const BufferRef& buffer = check.buffer;
    StorageExtent extent;

    extent.first = buffer.offset + buffer.size;

    // Find the extent of the declared ranges that match this binding.
    for (const auto& use : check.pass.buffers) {
        // Only uses of this buffer with the access the block needs count.
        if (!check.matches(use)) {
            continue;
        }

        // Each matching range must start and end inside the bound range.
        if (use.range.offset < buffer.offset || use.range.offset - buffer.offset >= buffer.size
            || use.range.size == 0
            || use.range.size > buffer.size - (use.range.offset - buffer.offset)) {
            throw std::runtime_error(
                check.pass.name + ": storage declaration exceeds its bound buffer"
            );
        }

        extent.first = std::min(extent.first, use.range.offset);
        extent.end = std::max(extent.end, use.range.offset + use.range.size);
        ++extent.intervals;
        extent.writable |= covers(use.state, kStorageWrite);
    }

    return extent;
}

// Throws unless the matching ranges of `check` join with no gap from `extent.first` to its end.
void require_no_gap(const StorageCheck& check, const StorageExtent& extent) {
    auto covered = extent.first;

    // Walk the declared ranges until they cover the whole span; the loop ends at `end` or a gap.
    while (covered < extent.end) {
        const auto previous = covered;

        // Each range that starts inside the covered part extends it.
        for (const auto& use : check.pass.buffers) {
            // Only ranges that match the binding count.
            if (use.range.offset <= covered && check.matches(use)) {
                covered = std::max(covered, use.range.offset + use.range.size);
            }
        }

        // No range moved the covered end, so there is a gap.
        if (covered == previous) {
            throw std::runtime_error(
                check.pass.name + ": dispatch storage range has an undeclared gap"
            );
        }
    }
}

// Throws unless `extent` is a declaration the binding of `check` may use.
void require_storage_declared(const StorageCheck& check, const StorageExtent& extent) {
    const std::string& name = check.pass.name;

    // A dispatch must declare at least one matching range for each binding.
    if (extent.intervals == 0) {
        throw std::runtime_error(
            name + ": dispatch binds an undeclared storage buffer or lacks matching access"
        );
    }

    // A writable block needs a write declaration.
    if (!check.block.read_only && !extent.writable) {
        throw std::runtime_error(name + ": writable shader storage requires a write declaration");
    }

    // Unless the pass indexes its storage, the declaration must start at the binding's offset.
    if (extent.first != check.buffer.offset && !check.pass.compute_indexed_storage) {
        throw std::runtime_error(name + ": storage declaration must cover the descriptor base");
    }

    // Join adjacent declarations for kernels that read one interval and write the next.
    if (extent.intervals > 1) {
        require_no_gap(check, extent);
    }

    // The declared span must be at least as large as the shader's block.
    if (extent.end - check.buffer.offset
        < static_cast<VkDeviceSize>(std::max(check.block.size, 1))) {
        throw std::runtime_error(name + ": dispatch storage range does not cover its shader block");
    }
}

}  // namespace

BufferRef compute_storage_binding(const ProgramBlock& block, BufferRef buffer) {
    const auto* pass = compute_pass();

    // Outside a compute pass, or for the dummy buffer, the binding is used as it is.
    if (!pass || buffer.buffer == g->dummy_buffer) {
        return buffer;
    }

    const StorageCheck check{*pass, compute_bindings(), block, buffer};
    const StorageExtent extent = storage_extent(check);

    require_storage_declared(check, extent);
    buffer.size = extent.end - buffer.offset;

    return buffer;
}

void validate_compute_outputs(std::span<const BufferRef> storage) {
    const auto* pass = compute_pass();

    // Outside a compute pass there is nothing to check.
    if (!pass) {
        return;
    }

    const auto bindings = compute_bindings();

    // Every declared write must be bound to the dispatch.
    for (const auto& use : pass->buffers) {
        // Reads need not be bound.
        if (use.state.access == graph::Access::Read || use.state.access == graph::Access::None) {
            continue;
        }

        // A declared write whose buffer the dispatch does not bind is an error.
        if (use.buffer.index >= bindings.size()
            || std::ranges::find(
                   storage, bindings[use.buffer.index].buffer.buffer, &BufferRef::buffer
               ) == storage.end()) {
            throw std::runtime_error(
                pass->name + ": dispatch does not bind its declared storage output"
            );
        }
    }
}

namespace {

// Returns the use of the open pass `scope` that declares `image` over `range` in `state`; null
// when none does.
const graph::ImageUse* declared_image_use(
    const GraphPipelineScope& scope, const Image& image, graph::ImageRange range, graph::State state
) {
    // Find a declared use of the same image that covers the range and state.
    for (const auto& use : scope.pass.images) {
        // A use whose binding index is past the bindings is skipped.
        if (use.image.index >= scope.bindings.size()) {
            continue;
        }

        const auto& bound = scope.bindings[use.image.index].image;

        // The declaration covers this image, range and state.
        if (bound && bound->image == image.image && covers(use.range, range)
            && covers(use.state, state)) {
            return &use;
        }
    }

    return nullptr;
}

}  // namespace

void validate_graph_image_access(
    const Image& image, graph::ImageRange range, graph::State state, bool partial_write
) {
    const GraphPipelineScope* scope = thread_state().active_pass;

    const graph::ImageUse* use =
        scope != nullptr ? declared_image_use(*scope, image, range, state) : nullptr;

    // Inside a graph pass, a declaration of this image access allows it.
    if (use != nullptr) {
        // A partial write needs a partial declaration.
        if (partial_write && !use->partial_write) {
            throw std::runtime_error(
                scope->pass.name + ": partial image write requires a partial declaration"
            );
        }

        return;
    }

    throw std::runtime_error("transfer image access is outside the owning graph pass declaration");
}

void validate_graph_buffer_access(VkBuffer buffer, graph::BufferRange range, graph::State state) {
    // Inside a graph pass, look for a declaration of this buffer access.
    if (thread_state().active_pass) {
        // Find a declared use of the same buffer that covers the range and state.
        for (const auto& use : thread_state().active_pass->pass.buffers) {
            // A use whose binding index is past the bindings is skipped.
            if (use.buffer.index >= thread_state().active_pass->bindings.size()) {
                continue;
            }

            const auto& bound = thread_state().active_pass->bindings[use.buffer.index].buffer;

            // Another buffer, a range before the binding, or another state cannot match.
            if (bound.buffer != buffer || range.offset < bound.offset
                || !covers(use.state, state)) {
                continue;
            }

            const auto offset = range.offset - bound.offset;

            // The range must lie inside the declared range of the bound buffer.
            if (offset >= use.range.offset && offset - use.range.offset <= use.range.size
                && range.size <= use.range.size - (offset - use.range.offset)) {
                return;
            }
        }
    }

    throw std::runtime_error("transfer buffer access is outside the owning graph pass declaration");
}

GraphPipelineScope::GraphPipelineScope(
    const graph::Pass& declaration,
    std::span<const GraphBinding> resources,
    const graph::PlannedPass& scheduled,
    VkCommandBuffer command
)
    : pass(declaration),
      bindings(resources),
      target(command),
      material_scope(next_material_scope().fetch_add(1, std::memory_order_relaxed)),
      m_commands(scheduled),
      m_previous(thread_state().active_pass) {
    // The recorded pass must be the one the graph compiled.
    if (declaration.name != scheduled.name || declaration.kind != scheduled.kind) {
        throw std::logic_error("recording declaration does not match its compiled pass");
    }

    thread_state().active_pass = this;
}

GraphPipelineScope::~GraphPipelineScope() {
    thread_state().active_pass = m_previous;
}

namespace {

// Whether a stencil face changes the stencil.
bool modifies(const StencilFace& face) {
    return face.sfail != gl::GL_KEEP || face.dpfail != gl::GL_KEEP || face.dppass != gl::GL_KEEP;
}

// What a draw into `target` uses of it, in the open pass `scope`.
DrawCheck draw_check(const GraphPipelineScope& scope, const Target& target) {
    const auto& state = g->state;
    const bool colour_write = std::ranges::any_of(state.colour_mask, std::identity{});
    const bool stencil = state.stencil_test && target.depth && has_stencil(target.depth->format);

    const bool stencil_write = stencil && (state.stencil_write_mask & 0xff) != 0
                               && (modifies(state.stencil_front) || modifies(state.stencil_back));

    return DrawCheck{
        scope.material_scope,
        target.colour,
        target.depth,
        target.colour ? target.colour->image : VK_NULL_HANDLE,
        target.depth ? target.depth->image : VK_NULL_HANDLE,
        (colour_write ? 1u : 0u) | (state.depth_test ? 2u : 0u)
            | (state.depth_test && state.depth_mask ? 4u : 0u) | (stencil ? 8u : 0u)
            | (stencil_write ? 16u : 0u)
    };
}

// Throws unless each attachment the open pass `scope` declares is the draw's own target.
void require_draw_attachments(const GraphPipelineScope& scope, const Target& target) {
    // Each attachment the pass declares must be the draw's own target.
    for (const auto& use : scope.pass.images) {
        const auto layout = use.state.layout;

        // Only colour and depth attachments are compared.
        if (layout != graph::Layout::ColourAttachment && layout != graph::Layout::DepthAttachment) {
            continue;
        }

        const auto* declared = scope.bindings[use.image.index].image.get();

        // A declared attachment that is not the draw's target is an error.
        if (declared
            != (layout == graph::Layout::ColourAttachment ? target.colour : target.depth)) {
            throw std::runtime_error(scope.pass.name + ": draw uses a different attachment");
        }
    }
}

}  // namespace

void validate_pipeline_draw(const Target& target) {
    const GraphPipelineScope* scope = thread_state().active_pass;

    // Outside a graph pass there is nothing to check.
    if (!scope) {
        return;
    }

    const DrawCheck check = draw_check(*scope, target);

    // The same draw state as the last check in this pass needs no new check.
    if (check == thread_state().last_draw_check
        && renderer::render_opt::enabled(renderer::render_opt::Opt::VkDrawCheckReuse)) {
        return;
    }

    require_draw_attachments(*scope, target);

    // Colour writes must be declared.
    if ((check.uses & 1u) != 0) {
        validate_attachment_access(target.colour, graph::Aspect::Colour, true);
    }

    // A depth test must be declared, as a write when the depth mask is on.
    if ((check.uses & 2u) != 0) {
        validate_attachment_access(target.depth, graph::Aspect::Depth, (check.uses & 4u) != 0);
    }

    // A stencil test must be declared, as a write when it changes the stencil.
    if ((check.uses & 8u) != 0) {
        validate_attachment_access(target.depth, graph::Aspect::Stencil, (check.uses & 16u) != 0);
    }

    thread_state().last_draw_check = check;
}

// Clears use attachment stages even when implemented as a native rendering load operation.
void validate_pipeline_clear(const Target& target, VkImageAspectFlags aspects) {
    // A colour clear is a colour write.
    if (aspects & VK_IMAGE_ASPECT_COLOR_BIT) {
        validate_attachment_access(target.colour, graph::Aspect::Colour, true);
    }

    // A depth clear is a depth write.
    if (aspects & VK_IMAGE_ASPECT_DEPTH_BIT) {
        validate_attachment_access(target.depth, graph::Aspect::Depth, true);
    }

    // A stencil clear is a stencil write.
    if (aspects & VK_IMAGE_ASPECT_STENCIL_BIT) {
        validate_attachment_access(target.depth, graph::Aspect::Stencil, true);
    }
}

void record_pipeline_command(
    VkCommandBuffer buffer,
    const graph::PipelineCommand& command,
    VkBuffer indirect,
    std::optional<graph::BufferRange> generated_arguments
) {
    // A pipeline command must be recorded inside its graph pass.
    if (!graph_pipeline_records(buffer)) {
        throw std::logic_error("pipeline command requires an owning graph pass on its stream");
    }

    const auto valid = graph::validate_pipeline_command(thread_state().active_pass->pass, command);

    // The command must match what the pass declares.
    if (!valid) {
        throw std::runtime_error(valid.error().message);
    }

    // Indexed indirect draws must read declared arguments.
    if (const auto* args = std::get_if<graph::DrawIndexedIndirect>(&command)) {
        validate_indirect_arguments(
            *thread_state().active_pass, *args, indirect, generated_arguments
        );
    }

    NativeCommandEncoder encoder{buffer};

    // Each command kind maps onto its own encoder call.
    if (const auto* draw = std::get_if<graph::Draw>(&command)) {
        encoder.draw(draw->vertices, draw->instances, draw->first_vertex, draw->first_instance);
    } else if (const auto* indexed = std::get_if<graph::DrawIndexed>(&command)) {
        encoder.draw_indexed(
            indexed->indices,
            indexed->instances,
            indexed->first_index,
            indexed->vertex_offset,
            indexed->first_instance
        );
    } else if (const auto* args = std::get_if<graph::DrawIndexedIndirect>(&command)) {
        // An indirect draw needs a Vulkan argument buffer.
        if (!indirect) {
            throw std::runtime_error("indirect draw requires a native argument buffer");
        }

        encoder.draw_indexed_indirect(indirect, args->offset, args->count, args->stride);
    } else {
        const auto& groups = std::get<graph::Dispatch>(command).groups;

        encoder.dispatch(groups[0], groups[1], groups[2]);
    }
}
}  // namespace openrac::vkgl::detail
