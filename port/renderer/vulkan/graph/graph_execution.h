// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Synchronous execution of declared passes on renderer-owned Vulkan images and storage buffers.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <source_location>
#include <span>
#include <string_view>

#include "renderer/graph/command_buffer.h"

namespace openrac::vkgl {
namespace detail {
class SurfaceBatch;
struct PreparedDispatch;
struct Program;
class GraphImmediateWork;
class GraphFixture;
}  // namespace detail
// Preserves valid incoming contents, or requires each imported range to be written before its first
// read.
enum class InitialContents : std::uint8_t {
    // Contents already in the resource are kept and may be read.
    Preserve,
    // Contents are undefined until a pass writes them.
    Discard
};

// Allows stable storage to reuse recorded shader visibility within the main command buffer.
enum class BufferVisibility : std::uint8_t {
    // Every read waits on a barrier.
    Conservative,
    // Shader reads made visible earlier in the main command buffer are tracked and not waited on
    // again.
    TrackShaderReads
};

// Combined shortlist kernels can capture metadata without declaring inactive sampler branches.
enum class ComputeInputs : std::uint8_t {
    // Sampled resources and uniform buffers.
    All,
    // Also capture storage blocks declared readonly. Writes still require explicit uses.
    WithReadOnlyStorage,
    // Only the uniform blocks.
    UniformBlocks
};

// One graph recording on the context's owning thread; bindings outlive all synchronous callbacks.
// Callbacks record existing GL-shaped commands, without reallocating imports or submitting frames.
class GraphExecution {
public:
    // Starts a recording, reusing the spare storage of an earlier one from the same call site
    // `site`.
    explicit GraphExecution(std::source_location site = std::source_location::current());
    // Puts the recording's storage back among the spares when it can be reused.
    ~GraphExecution();
    GraphExecution(const GraphExecution&) = delete;
    GraphExecution& operator=(const GraphExecution&) = delete;
    // Moves the recording; the moved-from object holds none.
    GraphExecution(GraphExecution&&) noexcept;
    // Moves the recording; the moved-from object holds none.
    GraphExecution& operator=(GraphExecution&&) noexcept;

    // Imports a renderer texture's actual allocation and entry state, with an explicit contents
    // policy.
    [[nodiscard]] Result<renderer::graph::ImageHandle> import_image(
        std::string_view name,
        unsigned texture,
        InitialContents contents = InitialContents::Preserve
    );
    // An undefined RGBA8 image for owned transfers within this recording. A compatible
    // temporary can reuse its backing image after its last declared use.
    [[nodiscard]] Result<renderer::graph::ImageHandle> create_transient_colour(
        std::string_view name, std::array<int, 2> extent
    );
    // Imports stable GPU storage, including its existing allocation offset and size in bytes.
    [[nodiscard]] Result<renderer::graph::BufferHandle> import_buffer(
        std::string_view name,
        unsigned buffer,
        InitialContents contents = InitialContents::Preserve,
        BufferVisibility visibility = BufferVisibility::Conservative
    );
    // Imports a read-only storage, texel or uniform-buffer view, retaining its actual allocation
    // offset.
    [[nodiscard]] Result<renderer::graph::BufferUse> read_buffer(
        std::string_view name,
        unsigned buffer,
        renderer::graph::Stage stages,
        bool instanced = false
    );
    // Imports the sampled texture view, preserving its actual aspect and mip range.
    [[nodiscard]] Result<renderer::graph::ImageUse> read_image(
        std::string_view name, unsigned texture, renderer::graph::Stage stages
    );
    // Appends descriptor-matched input reads, without changing `pass` when capture fails. Storage
    // accesses remain explicit; loose uniforms and immutable fallback descriptors stay
    // backend-owned.
    [[nodiscard]] Result<void> capture_compute_reads(
        renderer::graph::Pass& pass, ComputeInputs inputs = ComputeInputs::All
    );
    // Captures read-only graphics descriptors for the currently bound vertex/fragment program.
    // Callers promise all reflected graphics storage is read-only; failure leaves `pass` unchanged.
    [[nodiscard]] Result<void> capture_graphics_reads(renderer::graph::Pass& pass);
    // Imports a framebuffer attachment, including renderer-owned default or multisample storage.
    [[nodiscard]] Result<renderer::graph::ImageHandle> import_attachment(
        std::string_view name,
        unsigned framebuffer,
        renderer::graph::Aspect aspect,
        InitialContents contents = InitialContents::Preserve
    );
    // Appends one ordered declaration; exports have no callback.
    void add_pass(renderer::graph::Pass pass);
    // Returns an empty pass declaration named `name` for this graph.
    [[nodiscard]] renderer::graph::Pass make_pass(std::string_view name);
    // Registers an owned command buffer. Its declarations are checked before compilation.
    [[nodiscard]] Result<void> add_pass(
        renderer::graph::Pass pass, renderer::graph::CommandBuffer commands
    );
    // Compiles all accesses before recording; invokes each work pass's callback synchronously. Once
    // recording starts, this object is single-use even on failure; validation invokes no callback.
    // A null import policy compiles into reusable storage without caching the plan.
    [[nodiscard]] Result<void> run(
        const std::function<void(unsigned)>& record = {},
        std::optional<renderer::graph::PlanCache::Imports> imports =
            renderer::graph::PlanCache::Imports::Exact
    );
    // Compiles changing declarations into the recording's reusable plan storage.
    [[nodiscard]] Result<void> run_uncached(const std::function<void(unsigned)>& record = {});

    // Records prepared native or raster commands; captured bindings must outlive the enclosing
    // chain.
    [[nodiscard]] Result<void> run_prepared(
        const std::function<void(unsigned)>& record,
        renderer::graph::PlanCache::Imports imports = renderer::graph::PlanCache::Imports::Exact
    );
    // Runs a prepared callback that takes no pass index; same as the indexed overload otherwise.
    [[nodiscard]] Result<void> run_prepared(const std::function<void()>& record);
    // Freezes raster uniform values and framebuffer attachments before later setup can overwrite
    // them.
    [[nodiscard]] Result<void> run_raster(const std::function<void(unsigned)>& record);
    // Records ordered bucket work, inheriting and publishing the previous ordered callback's GL
    // state.
    [[nodiscard]] Result<void> run_ordered(const std::function<void()>& record);

private:
    friend class detail::SurfaceBatch;
    friend class detail::GraphImmediateWork;
    friend class detail::GraphFixture;
    // Adds a pass whose compute dispatch was prepared ahead. An error when the pass names resources
    // of another graph or does not match the dispatch.
    [[nodiscard]] Result<void> add_dispatch_pass(
        renderer::graph::Pass pass, detail::PreparedDispatch packet
    );
    // Records one compiled pass or the complete retained plan.
    [[nodiscard]] Result<void> record_work(
        unsigned index,
        const renderer::graph::PlannedPass& pass,
        const std::function<void(unsigned)>& record
    );
    // Records every pass of `plan` that is not culled, with its barriers. `coupled_layouts` is true
    // when a depth-stencil image is bound, so its two aspects move layout together.
    [[nodiscard]] Result<void> record_plan(
        const renderer::graph::Plan& plan,
        const std::function<void(unsigned)>& record,
        bool coupled_layouts
    );
    // Keeps alive each image `plan` uses until the frame ends, and marks it used on the main
    // stream when `main_stream`.
    void retain_plan_images(const renderer::graph::Plan& plan, bool main_stream);
    // Discards the contents of each image of `images` marked for discard, at its first use.
    void discard_first_uses(std::span<const renderer::graph::ImageUse> images, bool main_stream);
    // Moves each depth-stencil image of `images` to its use's layout, both aspects together.
    void move_coupled_layouts(std::span<const renderer::graph::ImageUse> images, bool main_stream);
    // Discards first uses, records the entry barriers of `pass` and, with `coupled_layouts`, moves
    // its depth-stencil images to their layouts.
    void enter_pass(
        const renderer::graph::PlannedPass& pass,
        std::span<const renderer::graph::ImageUse> images,
        bool main_stream,
        bool coupled_layouts
    );
    // Notes the buffer writes of the pass `declared`, dropping the reads they make stale.
    void note_buffer_writes(const renderer::graph::Pass& declared);
    // Records each image use of `images` as done (`completed`) or not.
    void track_accesses(std::span<const renderer::graph::ImageUse> images, bool completed);
    // Records work pass `index`; a failure marks the writes it may have made.
    [[nodiscard]] Result<void> record_work_pass(
        unsigned index,
        const renderer::graph::PlannedPass& pass,
        const std::function<void(unsigned)>& record,
        std::span<const renderer::graph::ImageUse> images
    );
    // An error when `plan` cannot run: no live context, a pass with no work and no callback, or
    // transient images in a graph that is not the main stream's own.
    [[nodiscard]] Result<void> plan_can_run(
        const renderer::graph::Plan& plan, const std::function<void(unsigned)>& record
    ) const;
    // Allocates the transient images and records `plan`, which may run; a callback's exception
    // becomes an error, a RecordingFailure is thrown on.
    [[nodiscard]] Result<void> record_checked_plan(
        const renderer::graph::Plan& plan,
        const std::function<void(unsigned)>& record,
        bool coupled_layouts
    );
    // Checks and records the compiled `plan` of this recording.
    [[nodiscard]] Result<void> execute_plan(
        const renderer::graph::Plan& plan, const std::function<void(unsigned)>& record
    );
    // Checks each transfer command without recording it.
    [[nodiscard]] Result<void> validate_commands(const renderer::graph::CommandBuffer& commands);
    // Records each transfer command; the first failure stops it.
    [[nodiscard]] Result<void> execute(const renderer::graph::CommandBuffer& commands);
    // Checks one transfer command and, when `encode` is true, records it.
    [[nodiscard]] Result<void> transfer_command(
        const renderer::graph::Command& command, bool encode
    );
    // Checks a whole-image copy or resolve and, when `encode` is true, records it.
    [[nodiscard]] Result<void> transfer_full_image(
        const renderer::graph::FullImageTransfer& transfer, bool encode
    );
    // Checks a graph blit and, when `encode` is true, records it.
    [[nodiscard]] Result<void> transfer_image_blit(
        const renderer::graph::ImageBlit& blit, bool encode
    );
    // Checks a buffer to image copy and, when `encode` is true, records it.
    [[nodiscard]] Result<void> transfer_buffer_to_image(
        const renderer::graph::BufferToImageCopy& copy, bool encode
    );
    // Checks a buffer copy and, when `encode` is true, records it.
    [[nodiscard]] Result<void> transfer_buffer(
        const renderer::graph::BufferCopy& copy, bool encode
    );
    // Adds reflected reads at `stages` to `pass`. Leaves `pass` untouched on failure.
    [[nodiscard]] Result<void> capture_shader_reads(
        renderer::graph::Pass& pass, renderer::graph::Stage stages, ComputeInputs inputs
    );
    // Captures real uniform-block allocation ranges.
    [[nodiscard]] Result<void> capture_uniform_reads(
        renderer::graph::Pass& reads, const detail::Program& program, renderer::graph::Stage stages
    );
    // Captures sampled image and texel-buffer allocations.
    [[nodiscard]] Result<void> capture_sampled_reads(
        renderer::graph::Pass& reads, const detail::Program& program, renderer::graph::Stage stages
    );
    // Captures storage allocation ranges, with compute restricted to readonly blocks.
    [[nodiscard]] Result<void> capture_storage_reads(
        renderer::graph::Pass& reads, const detail::Program& program, renderer::graph::Stage stages
    );
    // Owns declarations and borrowed allocation bindings until this synchronous recording ends.
    struct Recording;
    // The declarations and bindings of this recording; null after a move.
    std::unique_ptr<Recording> m_recording;
};
}  // namespace openrac::vkgl
