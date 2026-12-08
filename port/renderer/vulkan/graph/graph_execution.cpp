// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// GraphExecution's borrowed allocation bindings and synchronous command recording.
#include "renderer/vulkan/graph/graph_execution.h"

#include <algorithm>
#include <exception>
#include <stdexcept>
#include <utility>

#include "common/breadcrumbs.h"
#include "common/profiler.h"
#include "renderer/graph/breadcrumbs.h"
#include "renderer/vulkan/graph/graph_barriers.h"
#include "renderer/vulkan/graph/graph_execution_internal.h"
#include "renderer/vulkan/graph/graph_pipeline.h"
#include "renderer/vulkan/graph/surface_batch.h"

namespace openrac::vkgl {
namespace graph = renderer::graph;

namespace {
bool small_graph(const graph::Graph& builder) {
    return builder.resources().size() <= 64 && builder.passes().size() <= 32;
}

bool reusable_recording(const graph::Graph& builder) {
    // Classic world raster passes can reference hundreds of textures. Reuse their
    // storage without caching the frame-specific declarations as compiled plans.
    return small_graph(builder)
           || (builder.passes().size() == 1 && builder.resources().size() <= 2048);
}

Result<void> validate_coupled_layouts(
    std::span<const graph::Pass> passes, std::span<const detail::GraphBinding> bindings
) {
    // Depth and stencil share one layout, so one pass may not ask for two on the same subresources.
    for (const auto& pass : passes) {
        // Compare each image use with the uses before it in the same pass.
        for (std::size_t index = 0; index < pass.images.size(); ++index) {
            const auto& use = pass.images[index];
            const auto& image = *bindings[use.image.index].image;

            // Only formats with stencil couple the two aspects' layouts.
            if (!detail::has_stencil(image.format)) {
                continue;
            }

            // Each earlier use of the same image is a possible conflict.
            for (const auto& previous : std::span(pass.images).first(index)) {
                const auto& a = previous.range;
                const auto& b = use.range;

                // Two layouts on overlapping mips and layers of one depth-stencil image cannot both
                // hold.
                if (previous.image == use.image && previous.state.layout != use.state.layout
                    && a.first_mip < b.first_mip + b.mip_count
                    && b.first_mip < a.first_mip + a.mip_count
                    && a.first_layer < b.first_layer + b.layer_count
                    && b.first_layer < a.first_layer + a.layer_count) {
                    return unexpected(Error{pass.name + ": depth and stencil require one layout"});
                }
            }
        }
    }

    return {};
}
}  // namespace

std::array<std::unique_ptr<GraphExecution::Recording>, GraphExecution::Recording::kSpareCount>&
GraphExecution::Recording::spares() {
    thread_local std::array<std::unique_ptr<Recording>, kSpareCount> recordings;

    return recordings;
}

GraphExecution::GraphExecution(std::source_location site) {
    auto& spares = Recording::spares();

    // Builders from different call sites often have different pass and binding capacities.
    const auto spare = std::ranges::find_if(spares, [site](const auto& recording) {
        return recording && recording->site.line() == site.line()
               && recording->site.column() == site.column()
               && std::string_view(recording->site.file_name()) == site.file_name();
    });

    // A spare recording from the same call site is reused, with its storage.
    if (spare != spares.end()) {
        m_recording = std::move(*spare);
        return;
    }

    m_recording = std::make_unique<Recording>();
    m_recording->site = site;
}

GraphExecution::~GraphExecution() {
    // Only a recording that can be reused goes back to the spares.
    if (!m_recording || !reusable_recording(m_recording->graph)) {
        return;
    }

    auto& spares = Recording::spares();

    const auto spare =
        std::ranges::find_if(spares, [](const auto& recording) { return !recording; });
    m_recording->reset();

    // With no free slot, the oldest spare is dropped for this one.
    if (spare == spares.end()) {
        std::rotate(spares.begin(), spares.begin() + 1, spares.end());
        spares.back() = std::move(m_recording);
    } else {
        *spare = std::move(m_recording);
    }
}

void GraphExecution::Recording::reset() noexcept {
    // Recycle only empty builder storage. Bindings and packets retire at the usual scope boundary.
    packets.clear();
    bindings.clear();
    transient_images.clear();
    graph.clear();
    executed = false;
    trusted_reads = false;
    target = VK_NULL_HANDLE;
}

GraphExecution::GraphExecution(GraphExecution&&) noexcept = default;
GraphExecution& GraphExecution::operator=(GraphExecution&&) noexcept = default;

graph::Pass GraphExecution::make_pass(std::string_view name) {
    return m_recording->graph.make_pass(name);
}

void GraphExecution::add_pass(graph::Pass pass) {
    // A graph cannot grow after it ran.
    if (m_recording->executed) {
        throw std::logic_error("cannot append to an executed graph");
    }

    m_recording->graph.add_pass(std::move(pass));
}

Result<void> GraphExecution::add_pass(graph::Pass pass, graph::CommandBuffer commands) {
    // A late or empty command buffer is refused.
    if (m_recording->executed || commands.commands().empty()) {
        return unexpected(Error{pass.name + ": cannot attach an empty or late command buffer"});
    }

    // The pass may only name resources of this graph.
    if (auto owned = m_recording->graph.validate_handles(pass); !owned) {
        return owned;
    }

    auto valid = commands.validate(pass);

    // The commands must match the pass's declaration.
    if (!valid) {
        return valid;
    }

    auto bindings = validate_commands(commands);

    // The commands' bindings must be valid.
    if (!bindings) {
        return bindings;
    }

    const auto index = static_cast<unsigned>(m_recording->graph.passes().size());

    m_recording->packets.push_back({index, std::move(commands)});

    // If the pass cannot be added, its packet is taken back out.
    try {
        add_pass(std::move(pass));
    } catch (...) {
        m_recording->packets.pop_back();
        throw;
    }

    return {};
}

Result<void> GraphExecution::add_dispatch_pass(graph::Pass pass, detail::PreparedDispatch packet) {
    // The pass may only name resources of this graph.
    if (auto owned = m_recording->graph.validate_handles(pass); !owned) {
        return owned;
    }

    auto valid = graph::validate_pipeline_command(pass, packet.command);

    // The dispatch must match the pass's declaration.
    if (!valid) {
        return valid;
    }

    // Surface preparation validated the immutable descriptors against this same pass.
    const auto index = static_cast<unsigned>(m_recording->graph.passes().size());

    m_recording->packets.push_back({index, std::move(packet)});

    // If the pass cannot be added, its packet is taken back out.
    try {
        add_pass(std::move(pass));
    } catch (...) {
        m_recording->packets.pop_back();
        throw;
    }

    return {};
}

// Records one work packet under its compiled resource contract.
Result<void> GraphExecution::record_work(
    unsigned index, const graph::PlannedPass& pass, const std::function<void(unsigned)>& record
) {
    using namespace detail;
    const bool main_stream =
        m_recording->target == VK_NULL_HANDLE || m_recording->target == frame().main;
    const GraphPipelineScope pipeline_pass{
        m_recording->graph.passes()[index],
        m_recording->bindings,
        pass,
        main_stream ? VK_NULL_HANDLE : m_recording->target
    };
    const auto* work = m_recording->work_at(index);

    // Recorded command buffers run as they are; callbacks and dispatches go below.
    if (const auto* commands = std::get_if<graph::CommandBuffer>(work)) {
        const auto recorded = execute(*commands);

        // A command buffer that fails to run stops the plan.
        if (!recorded) {
            return recorded;
        }
    } else {
        const auto* dispatch = std::get_if<detail::PreparedDispatch>(work);

        // Work that is not a prepared dispatch is a record callback.
        if (!dispatch) {
            // A throwing callback drops its deferred draws before the error leaves.
            try {
                record(index);
            } catch (...) {
                // Work deferred by a failed callback must not escape its graph pass.
                g->gpu.pending_count = 0;
                throw;
            }
        } else {
            const stats::Scope timing(pass.name, stats::kGpu);

            record_prepared_dispatch(*dispatch);
        }

        // A deferred indirect batch belongs to this pass, even if the next pass
        // retains the same attachments and does not end rendering.
        if (main_stream) {
            gpu_flush_draws();
        }
    }

    return {};
}

// Retains allocations and records capture events around the ordered pass plan.
Result<void> GraphExecution::record_plan(
    const graph::Plan& plan, const std::function<void(unsigned)>& record, bool coupled_layouts
) {
    using namespace detail;
    const profiling::Zone timing("Record graph plan");
    const bool main_stream = m_recording->command() == frame().main;

    // Finish any batch queued by the enclosing draw before entering a nested pass.
    // Its commands belong to the enclosing scope and must precede the new plan's barriers.
    if (main_stream && std::ranges::any_of(plan.passes, [](const auto& pass) {
            return pass.kind == graph::PassKind::Work || !pass.barriers.empty();
        })) {
        gpu_flush_draws();
    }

    // Barriers retain imported images even if a later callback throws before binding descriptors.
    for (std::size_t index = 0; index < m_recording->bindings.size(); ++index) {
        const auto& image = m_recording->bindings[index].image;

        // Images the plan does not use are skipped.
        if (!image || !plan.resources[index].first) {
            continue;
        }

        // Upload-only images can stay on the upload stream until the main stream uses them.
        if (main_stream) {
            image->touched = g->recording;
        }

        frame().lifetime.retain(image);
    }

    // Legacy attachment recording may remain active between declared graphics passes.
    bool entry = true;

    // Record each pass of the plan in order.
    for (unsigned index = 0; index < plan.passes.size(); ++index) {
        const auto& pass = plan.passes[index];

        // Passes the plan culled record nothing.
        if (pass.culled) {
            continue;
        }

        const profiling::Zone pass_timing(pass.name);

        graph::BreadcrumbScope operation{
            pass.kind == graph::PassKind::Work ? "graph pass" : "graph export", pass.name
        };

        // GPU breadcrumbs mark the start of each work pass.
        if (pass.kind == graph::PassKind::Work && g->gpu_breadcrumbs) {
            record_gpu_breadcrumb(frame().main, pass.name, false);
        }

        const auto event = capture_graph_pass(plan, index, entry);

        entry = false;
        const auto& declared = m_recording->graph.passes()[index];
        const auto& images = declared.images;

        // An image marked for discard is discarded at its first use in the plan.
        for (const auto& use : images) {
            auto& binding = m_recording->bindings[use.image.index];

            // The discard is done once.
            if (std::exchange(binding.discard_image, false)) {
                // Finish deferred stores before discarding at the image's first use.
                if (main_stream) {
                    end_rendering_for(binding.image.get());
                }

                discard_image_contents(*binding.image, whole_image(*binding.image));
            }
        }

        m_recording->enter(pass);
        const auto track_accesses = [&](bool completed) {
            // Record each image use of the pass, as done or not.
            for (const auto& use : images) {
                record_graph_image_access(
                    *m_recording->bindings[use.image.index].image, use, completed
                );
            }
        };

        // Depth-stencil images move to the pass's layout here, as one layout covers both aspects.
        if (coupled_layouts) {
            // Check each image use of the pass.
            for (const auto& use : images) {
                auto& image = *m_recording->bindings[use.image.index].image;

                // A stencil image not yet in the use's layout needs a barrier.
                if (has_stencil(image.format)
                    && !image_has_layout(image, use.range, layout_of(use.state.layout))) {
                    // The barrier cannot be recorded inside the open render pass.
                    if (main_stream) {
                        end_rendering();
                    }

                    record_coupled_image_layout(m_recording->command(), image, use);
                }
            }
        }

        // Exports make graph writes visible to subsequent legacy consumers without GPU work.
        if (pass.kind == graph::PassKind::Work) {
            // A pass that writes a buffer marks buffer writes as not yet visible.
            if (std::ranges::any_of(declared.buffers, [](const auto& use) {
                    return use.state.access == graph::Access::Write
                           || use.state.access == graph::Access::ReadWrite;
                })) {
                note_buffer_write();
            }

            // Buffers the pass writes lose their record of visible reads.
            if (!g->buffer_visibility.empty()) {
                // Check each buffer use of the pass.
                for (const auto& use : declared.buffers) {
                    // Only writes change what reads can see.
                    if (use.state.access != graph::Access::Read) {
                        const auto buffer = m_recording->bindings[use.buffer.index].buffer.buffer;

                        invalidate_graph_buffer_reads(buffer, use.range);
                    }
                }
            }

            Result<void> recorded;
            const auto image_work = NativeCommandEncoder::image_work_count();

            const auto invalidate_failed_writes = [&] {
                // Rejected operations can emit barriers before validation fails. Only work
                // that could have written an image invalidates the declared outputs.
                if (NativeCommandEncoder::image_work_count() != image_work) {
                    track_accesses(false);
                }
            };

            // A throwing pass marks the writes it may have made, then rethrows.
            try {
                recorded = record_work(index, pass, record);
            } catch (...) {
                invalidate_failed_writes();
                throw;
            }

            // A failed pass marks its writes and ends any frame capture.
            if (!recorded) {
                invalidate_failed_writes();
                abort_frame_capture(recorded.error().message);
                return recorded;
            }

            // GPU breadcrumbs mark the end of each work pass.
            if (g->gpu_breadcrumbs) {
                record_gpu_breadcrumb(frame().main, pass.name, true);
            }
        }

        // A compatible read may have no barrier, but still participates in the next scope's
        // hazards.
        track_accesses(true);
        complete_graph_pass(plan, index, event);
        operation.complete();
    }

    return {};
}

Result<void> GraphExecution::run_uncached(const std::function<void(unsigned)>& record) {
    return run(record, std::nullopt);
}

Result<void> GraphExecution::run(
    const std::function<void(unsigned)>& record, std::optional<graph::PlanCache::Imports> imports
) {
    using namespace detail;
    graph::BreadcrumbScope operation{"graph recording"};

    // Replaying imported entry states after GPU writes would use stale layouts and visibility
    // scopes.
    if (m_recording->executed) {
        return unexpected(Error{"graph recording has already executed"});
    }

    // Surface preparation freezes compute bindings now and executes only after the shared compile.
    if (m_recording->target == VK_NULL_HANDLE && detail::collecting_surface_chain()) {
        auto collected = detail::collect_surface_graph(*this, record, detail::SurfaceWork::Compute);

        // The operation is complete only when the collect succeeded.
        if (collected) {
            operation.complete();
        }

        return collected;
    }

    const auto execute_plan = [&](const graph::Plan& plan) -> Result<void> {
        // All callbacks and barriers belong to one active renderer context.
        const bool backend_recording =
            g && g->device != VK_NULL_HANDLE && m_recording->target != VK_NULL_HANDLE;

        // Running needs a live context, and a callback for every pass with no work of its own.
        if (!g || (!g->open && !backend_recording)
            || (!record && m_recording->needs_callback(&plan))) {
            return unexpected(
                Error{"graph execution requires an active context and work for every pass"}
            );
        }

        // Transient images are only for main-stream graphs with no callback.
        if (!m_recording->transient_images.empty()
            && (record || m_recording->target != VK_NULL_HANDLE)) {
            return unexpected(
                Error{"transient images require an owned main-stream transfer graph"}
            );
        }

        const bool coupled_layouts =
            std::ranges::any_of(m_recording->bindings, [](const auto& binding) {
                return binding.image && has_stencil(binding.image->format);
            });

        // With a depth-stencil image bound, check its layouts before any work.
        if (coupled_layouts) {
            const auto layouts =
                validate_coupled_layouts(m_recording->graph.passes(), m_recording->bindings);

            // Conflicting layouts stop the run.
            if (!layouts) {
                return layouts;
            }
        }

        // Backend errors stay inside this module and are returned to the provider as diagnostics.
        try {
            // Transient images get their memory before recording.
            if (!m_recording->transient_images.empty()) {
                // A failed allocation stops the run.
                if (auto allocated = m_recording->allocate_transient_images(plan); !allocated) {
                    return allocated;
                }
            }

            // A plan with every pass culled has nothing to record.
            if (plan.culled_passes != 0 && plan.culled_passes == plan.passes.size()) {
                m_recording->executed = true;
                operation.complete();
                return {};
            }

            prepare_frame();
            m_recording->executed = true;

            auto recorded = record_plan(plan, record, coupled_layouts);

            // The operation is complete only when the plan recorded.
            if (recorded) {
                operation.complete();
            }

            return recorded;
        } catch (const RecordingFailure& failure) {
            abort_frame_capture(failure.what());
            throw;
        } catch (const std::exception& failure) {
            abort_frame_capture(failure.what());
            return unexpected(Error{failure.what()});
        } catch (...) {
            abort_frame_capture("graph recording callback threw an unknown exception");
            return unexpected(Error{"graph recording callback threw an unknown exception"});
        }
    };

    const auto& builder = m_recording->graph;
    const auto retention = frame_capture_retention();

    // Leave transient upload ranges and diagnostic captures outside the recurring draw cache.
    if (imports && g && g->open && retention == graph::DeclarationRetention::Discard
        && (m_recording->target == VK_NULL_HANDLE || m_recording->target == frame().main)
        && m_recording->transient_images.empty() && small_graph(builder)) {
        // The compile cache is made on first use, with 8 entries.
        if (!m_recording->cache) {
            m_recording->cache.emplace(8);
        }

        // This recording owns the cache throughout execution, including nested callbacks.
        const auto compiled = m_recording->cache->compile_borrowed(builder, *imports);

        // A failed compile is returned to the caller.
        if (!compiled) {
            return unexpected(compiled.error());
        }

        return execute_plan(**compiled);
    }

    const auto compiled = builder.compile_into(m_recording->compiled, retention);

    // A failed compile is returned to the caller.
    if (!compiled) {
        return unexpected(compiled.error());
    }

    return execute_plan(m_recording->compiled);
}

const GraphExecution::Recording::Work* GraphExecution::Recording::work_at(unsigned index) const {
    const auto found = std::ranges::lower_bound(packets, index, {}, &Packet::index);

    return found != packets.end() && found->index == index ? &found->work : nullptr;
}

bool GraphExecution::Recording::needs_callback(const graph::Plan* plan) const {
    const auto passes = graph.passes();

    // Any kept work pass with no recorded work needs the callback.
    for (unsigned index = 0; index < passes.size(); ++index) {
        // A work pass that is kept and has no work of its own.
        if (passes[index].kind == graph::PassKind::Work && (!plan || !plan->passes[index].culled)
            && !work_at(index)) {
            return true;
        }
    }

    return false;
}

Result<void> GraphExecution::run_prepared(
    const std::function<void(unsigned)>& record, graph::PlanCache::Imports imports
) {
    // Prepared callbacks explicitly retain their bindings through the enclosing execution scope.
    if (detail::collecting_surface_chain()) {
        return detail::collect_surface_graph(*this, record, detail::SurfaceWork::Prepared);
    }

    return run(record, imports);
}

Result<void> GraphExecution::run_prepared(const std::function<void()>& record) {
    // While collecting a surface chain, the graph is collected, not run.
    if (detail::collecting_surface_chain()) {
        return detail::collect_surface_graph(*this, record, detail::SurfaceWork::Prepared);
    }

    // With no callback there is nothing prepared to record.
    if (!record) {
        return run();
    }

    return run([&record](unsigned) { record(); });
}

Result<void> GraphExecution::run_raster(const std::function<void(unsigned)>& record) {
    // Temporal shaders reuse programs and framebuffer names between distinct prepared passes.
    if (detail::collecting_surface_chain()) {
        return detail::collect_surface_graph(*this, record, detail::SurfaceWork::Raster);
    }

    return run(record);
}

Result<void> GraphExecution::run_ordered(const std::function<void()>& record) {
    // Full bucket callbacks inherit live state only after all preceding declared work has executed.
    if (detail::collecting_surface_chain()) {
        return detail::collect_surface_graph(*this, record, detail::SurfaceWork::Ordered);
    }

    // With no callback there is nothing ordered to record.
    if (!record) {
        return run();
    }

    return run([&record](unsigned) { record(); });
}

void GraphExecution::Recording::enter(const graph::PlannedPass& pass) {
    using namespace detail;
    const bool main_stream = target == VK_NULL_HANDLE || target == frame().main;

    const auto already_visible = [&](const graph::Barrier& barrier) {
        return main_stream && !g->buffer_visibility.empty()
               && std::holds_alternative<graph::BufferRange>(barrier.range)
               && graph_buffer_reads_visible(bindings.at(barrier.resource).buffer.buffer, barrier);
    };
    // A pass that only draws on into the open pass's own attachments, in the layout they are in,
    // goes on in that pass, as before the graph: draws in one pass are kept in order already, and
    // each new pass stores and loads the whole frame (MSAA too), which a tiled phone GPU pays
    // dearly.
    const auto continues = [&](const graph::Barrier& barrier) {
        const auto& image = bindings.at(barrier.resource).image;
        const bool attachment = barrier.after.layout == graph::Layout::ColourAttachment
                                || barrier.after.layout == graph::Layout::DepthAttachment;
        return g->rendering && image && attachment && barrier.before.layout == barrier.after.layout
               && (image.get() == g->rendering_target.colour
                   || image.get() == g->rendering_target.depth);
    };
    const bool stale = main_stream && trusted_reads && !buffer_writes_visible();

    // A pass whose barriers are all continuations or already visible needs no barriers.
    if (!stale && !(main_stream && pass.separate)
        && std::all_of(pass.barriers.begin(), pass.barriers.end(), [&](const auto& barrier) {
               return continues(barrier) || already_visible(barrier);
           })) {
        return;
    }

    const profiling::Zone timing("Record graph barriers");

    // Independent uploads/readbacks do not interrupt an open main-stream pass.
    if (main_stream) {
        end_rendering(PassEnd::Graph);
    }

    const auto command = this->command();
    GraphBarrierBatch batch(command);

    // Main-stream reads of buffers need a barrier when earlier writes are not yet visible.
    if (main_stream
        && (stale
            || (!buffer_writes_visible()
                && std::ranges::any_of(pass.barriers, [](const auto& transition) {
                       return std::holds_alternative<graph::BufferRange>(transition.range)
                              && transition.after.access == graph::Access::Read;
                   })))) {
        batch.add(buffer_writes_barrier());
        note_buffer_writes_visible();
    }

    // Exact buffer ranges allow one allocation to hold several independent depth mips.
    for (const auto& transition : pass.barriers) {
        auto& binding = bindings.at(transition.resource);

        // Images need layout transitions; buffers need only exact memory-range dependencies.
        if (binding.image) {
            // A transient image reused from an earlier lifetime first waits for that lifetime's
            // accesses.
            if (binding.transient_image && transition.from_import
                && binding.image->layout != VK_IMAGE_LAYOUT_UNDEFINED) {
                // The graph sees undefined contents at each logical first use. The backing image
                // must finish its previous transfer accesses before the next lifetime writes it.
                auto handoff = transition;

                handoff.before = imported_state(binding.image->layout).value();
                handoff.before.access = graph::Access::ReadWrite;
                record_graph_image_barrier(command, handoff, *binding.image, 0, &batch);
            } else {
                record_graph_image_barrier(command, transition, *binding.image, 0, &batch);
            }
        } else if (!already_visible(transition)) {
            const auto& buffer =
                std::get<graph::BufferDesc>(graph.resources()[transition.resource].description);
            detail::record_graph_buffer_barrier(batch, transition, binding.buffer, buffer.kind);
        }
    }
}
}  // namespace openrac::vkgl
