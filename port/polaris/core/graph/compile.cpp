// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Fixed-order compilation with partial contents tracking and all-reader dependency retention.
#include <algorithm>
#include <array>
#include <limits>
#include <tuple>
#include <type_traits>
#include <utility>

#include "common/profiler.h"
#include "polaris/core/graph/breadcrumbs.h"
#include "polaris/core/graph/frame_graph.h"
#include "polaris/core/graph/graph_internal.h"

namespace openrac::renderer::graph {
namespace {
// Number of Layout values, Present being the last.
constexpr unsigned kLayoutCount = static_cast<unsigned>(Layout::Present) + 1;

// One nonoverlapping byte/cell interval; readers retain every pass since its last writer.
struct Span {
    std::uint64_t begin = 0;         // First included byte/cell.
    std::uint64_t end = 0;           // Exclusive end.
    State state;                     // Most recent write or union of compatible reads.
    bool defined = false;            // Whether its contents can be read.
    std::optional<unsigned> writer;  // Most recent graph writer, not an imported external writer.
    std::optional<unsigned> last_reader;    // Most recent reader since the writer.
    std::vector<unsigned> earlier_readers;  // Allocate only once a second reader is recorded.
    bool accessed = false;                  // A use in this plan has touched the span.
};

// One resource's history while a plan is compiled.
struct ResourceUses {
    std::array<Stage, kLayoutCount> reader_scopes{};  // All reader stages, per layout.
    std::vector<Span> spans;                          // Intervals in order, covering the resource.
    bool repeated = false;  // More than one normalised interval, possibly in the same pass.
};

// Pairs of (producer pass, consumer pass) whose contents link them, for culling.
using Producers = std::vector<std::pair<unsigned, unsigned>>;

// Storage reused between compiles on one thread.
struct CompileScratch {
    std::vector<ResourceUses> histories;  // Per resource.
    std::vector<detail::Use> uses;        // Every pass's normalised uses, in pass order.
    std::vector<detail::Use> sorted;      // Scratch for sorting one pass's uses.
    Producers producers;                  // Producer edges found while planning.
};

// Adds an ordering edge once, avoiding self-dependencies from duplicate read-only views.
void dependency(Plan& plan, unsigned source, unsigned destination, unsigned resource) {
    // A pass never waits on itself.
    if (source == destination) {
        return;
    }

    // Only edges emitted for this pass can be duplicates.
    for (auto edge = plan.dependencies.rbegin();
         edge != plan.dependencies.rend() && edge->destination == destination;
         ++edge) {
        // Edges into one pass are added together, so only the latest run is searched for a repeat.
        if (edge->source == source && edge->resource == resource) {
            return;
        }
    }

    plan.dependencies.push_back({source, destination, resource});
}

// Orders all accesses that can conflict, including layout changes between read-only passes.
void order(Plan& plan, const Span& span, const detail::Use& use, unsigned pass) {
    // Every consumer follows the producer of its current contents.
    if (span.writer) {
        dependency(plan, *span.writer, pass, use.resource);
    }

    // Writers and layout changes must wait for every overlapping reader.
    if (detail::writes(use.state.access) || span.state.layout != use.state.layout) {
        // Compatible reads accumulate until an access needs exclusive ownership.
        for (const unsigned reader : span.earlier_readers) {
            dependency(plan, reader, pass, use.resource);
        }

        // The newest reader is kept apart from the earlier ones and waits the same way.
        if (span.last_reader) {
            dependency(plan, *span.last_reader, pass, use.resource);
        }
    }
}

// One use applied to a resource's history: the use, its pass, the stages a read barrier makes
// visible, and where the producers a pass keeps alive are noted (none when not culling).
struct UseStep {
    const detail::Use& use;          // The access.
    unsigned pass = 0;               // The pass making it.
    Stage reader_scope{};            // The stages a barrier to a read makes visible.
    Producers* producers = nullptr;  // The (producer, consumer) pairs; null when not culling.
};

// Notes the pass that wrote `span`'s contents as a producer of `step`'s pass, when the use reads
// or keeps part of them.
void note_producer(const Span& span, const UseStep& step) {
    const detail::Use& use = step.use;

    // Liveness follows contents, so a full overwrite and ordering-only edges keep no producer.
    const bool preserves_partial =
        use.partial_write && use.load != Load::Discard && use.store == Store::Preserve;

    // A pass that reads, or keeps part of, contents another pass wrote keeps that pass alive.
    if (step.producers && span.writer && *span.writer != step.pass && use.load != Load::Clear
        && (detail::reads(use.state.access) || preserves_partial)) {
        step.producers->emplace_back(*span.writer, step.pass);
    }
}

// Adds the barrier from `span`'s state to the use's, when the layout changes or memory is at risk.
void add_barrier(Plan& plan, const Span& span, const UseStep& step, bool layout_change) {
    const detail::Use& use = step.use;

    const bool hazard = span.state.access != Access::None
                        && (detail::writes(span.state.access) || detail::writes(use.state.access));

    // Memory hazards require barriers even when the image layout stays unchanged.
    if (layout_change || hazard) {
        State destination = use.state;

        // Later readers can reuse this visibility. Track only actual accesses in span.state.
        if (destination.access == Access::Read) {
            destination.stages = step.reader_scope;
        }

        plan.passes[step.pass].barriers.push_back(
            {use.resource,
             detail::public_range(plan.resources[use.resource], span.begin, span.end),
             span.state,
             destination,
             !span.accessed}
        );
    }
}

// Moves `span`'s writer and readers on past the use.
void advance_history(const Plan& plan, Span& span, const UseStep& step) {
    const detail::Use& use = step.use;

    // A writer replaces the contents and completes the previous reader history.
    if (detail::writes(use.state.access)) {
        span.writer = step.pass;
        span.last_reader.reset();
        span.earlier_readers.clear();
        span.defined = use.store != Store::Discard
                       && (use.load == Load::Clear || !use.partial_write
                           || (use.load != Load::Discard && span.defined));
    } else if (plan.resources[use.resource].last != step.pass && span.last_reader != step.pass) {
        // The previous last reader joins the earlier readers before this pass takes its place.
        if (span.last_reader) {
            span.earlier_readers.push_back(*span.last_reader);
        }

        span.last_reader = step.pass;
    }
}

// Checks defined contents before emitting a barrier or changing the interval's history.
Result<void> apply(Plan& plan, Span& span, const UseStep& step) {
    const detail::Use& use = step.use;

    // A clear supplies defined attachment contents before a read/write operation.
    if (detail::reads(use.state.access) && !span.defined && use.load != Load::Clear) {
        return unexpected(
            Error{"read of unwritten contents: " + plan.resources[use.resource].name}
        );
    }

    note_producer(span, step);
    order(plan, span, use, step.pass);
    const bool layout_change = span.state.layout != use.state.layout;

    add_barrier(plan, span, step, layout_change);

    State after = use.state;

    // A subsequent writer must wait for every compatible reader stage, not only the last one.
    if (!layout_change && span.state.access == Access::Read && after.access == Access::Read) {
        after.stages = after.stages | span.state.stages;
    }

    advance_history(plan, span, step);
    span.state = after;
    span.accessed = true;

    return {};
}

// Splits a span at an interior boundary and returns the index of the right half.
std::size_t split_span(std::vector<Span>& spans, std::size_t index, std::uint64_t boundary) {
    Span right = spans[index];

    right.begin = boundary;
    spans[index].end = boundary;
    spans.insert(spans.begin() + index + 1, std::move(right));

    return index + 1;
}

// Updates touched intervals in place, copying history only when a boundary splits a span.
Result<void> apply_range(Plan& plan, std::vector<Span>& spans, const UseStep& step) {
    const detail::Use& use = step.use;

    const auto first = std::upper_bound(
        spans.begin(), spans.end(), use.begin, [](std::uint64_t begin, const Span& span) {
            return begin < span.end;
        }
    );
    auto index = static_cast<std::size_t>(first - spans.begin());

    // Validated uses are nonempty and wholly within the span partition.
    if (spans[index].begin < use.begin) {
        index = split_span(spans, index, use.begin);
    }

    // Apply the use to each span it covers, splitting the last one at the use's end.
    for (; index < spans.size() && spans[index].begin < use.end; ++index) {
        // A span reaching past the use is split so only the covered part changes.
        if (spans[index].end > use.end) {
            split_span(spans, index, use.end);
        }

        // The first failing span stops the walk.
        if (auto applied = apply(plan, spans[index], step); !applied) {
            return unexpected(applied.error());
        }
    }

    return {};
}

Span imported_span(const Resource& resource, std::uint64_t begin, std::uint64_t end) {
    return std::visit(
        [=](const auto& desc) { return Span{begin, end, desc.initial, desc.defined, {}, {}, {}}; },
        resource.description
    );
}

void initialise_spans(const Resource& resource, std::vector<Span>& spans) {
    spans.push_back(imported_span(resource, 0, detail::extent(resource)));
    const auto* image = std::get_if<ImageDesc>(&resource.description);

    // Buffers have no initial ranges, so one span covers them.
    if (!image) {
        return;
    }

    // Each initial range splits the spans at its edges and sets its own entry state.
    for (const auto& entry : image->initial_ranges) {
        detail::for_each_image_interval(*image, entry.range, [&](auto begin, auto end) {
            const auto first = std::ranges::upper_bound(spans, begin, {}, &Span::end);
            auto index = static_cast<std::size_t>(first - spans.begin());

            // Split the span that starts before the range.
            if (spans[index].begin < begin) {
                index = split_span(spans, index, begin);
            }

            // Split the span that ends past the range.
            if (spans[index].end > end) {
                split_span(spans, index, end);
            }
            spans[index].state = entry.contents.state;
            spans[index].defined = entry.contents.defined;
        });
    }
}

// Applies one use to its resource's history, planning its barriers and dependencies.
Result<void> apply_use(
    Plan& plan, ResourceUses& history, const detail::Use& use, unsigned pass, Producers* producers
) {
    const auto& resource = plan.resources[use.resource];
    const auto scope = history.reader_scopes[static_cast<unsigned>(use.state.layout)];
    const auto* image = std::get_if<ImageDesc>(&resource.description);

    // A sole use needs only its exact range and the import's uniform entry state.
    if (!history.repeated && (!image || image->initial_ranges.empty())) {
        auto span = imported_span(resource, use.begin, use.end);

        return apply(plan, span, {use, pass, scope, producers});
    }

    // The first repeated use of a resource builds its spans from the import.
    if (history.spans.empty()) {
        initialise_spans(resource, history.spans);
    }

    return apply_range(plan, history.spans, {use, pass, scope, producers});
}

// Normalises all declarations before planning any barriers.
Result<void> pass_uses(const Graph& graph, const Plan& plan, CompileScratch& scratch) {
    const profiling::Zone timing("Normalize graph uses");
    const auto passes = graph.passes();
    auto& result = scratch.uses;

    result.clear();
    std::size_t declarations = 0;

    // Count the declarations so the use list is sized once.
    for (const auto& pass : passes) {
        declarations += pass.images.size() + pass.buffers.size();
    }

    result.reserve(declarations);

    // Keep normalized uses grouped in declaration order.
    for (unsigned index = 0; index < passes.size(); ++index) {
        const auto& pass = passes[index];

        // Every handle must come from this graph before its uses are read.
        if (auto owned = graph.validate_handles(pass); !owned) {
            return owned;
        }

        const auto first = result.size();

        // Turn the pass's declarations into sorted, checked uses.
        if (auto normalised = detail::normalise(pass, plan.resources, result, scratch.sorted);
            !normalised) {
            return unexpected(Error{pass.name + ": " + normalised.error().message});
        }

        // Tag the pass's new uses with its index.
        for (auto& use : std::span(result).subspan(first)) {
            use.pass = index;
        }
    }

    return {};
}

// Sets each resource's first and last live pass and gathers its reader stages per layout.
void find_lifetimes(Plan& plan, CompileScratch& scratch) {
    // The history list only grows, so its storage is reused across compiles.
    if (scratch.histories.size() < plan.resources.size()) {
        scratch.histories.resize(plan.resources.size());
    }

    // Reset each resource's first and last use and its history.
    for (std::size_t index = 0; index < plan.resources.size(); ++index) {
        plan.resources[index].first.reset();
        plan.resources[index].last.reset();
        auto& history = scratch.histories[index];

        history.reader_scopes.fill(Stage::None);
        history.spans.clear();
        history.repeated = false;
    }

    // Record each resource's first and last live pass and the stages that read it per layout.
    for (const auto& use : scratch.uses) {
        // Culled passes do not count toward a resource's lifetime.
        if (plan.passes[use.pass].culled) {
            continue;
        }

        auto& resource = plan.resources[use.resource];
        auto& history = scratch.histories[use.resource];

        // A second use means the resource needs per-span history.
        if (resource.first) {
            history.repeated = true;
        } else {
            resource.first = use.pass;
        }

        resource.last = use.pass;

        // Gather all reader stages per layout, so a barrier into a read covers every reader.
        if (use.state.access == Access::Read) {
            auto& stages = history.reader_scopes[static_cast<unsigned>(use.state.layout)];

            stages = stages | use.state.stages;
        }
    }
}

// Plans every live pass's barriers and dependencies, recording producer edges when asked.
Result<void> plan_barriers(Plan& plan, CompileScratch& scratch, Producers* producers) {
    plan.dependencies.clear();

    // Barriers are rebuilt from the start each time.
    for (auto& pass : plan.passes) {
        pass.barriers.clear();
    }

    find_lifetimes(plan, scratch);

    // Apply every use in pass order, building barriers and dependencies.
    for (const auto& use : scratch.uses) {
        const auto& pass = plan.passes[use.pass];

        // Culled passes add no barriers or dependencies.
        if (pass.culled) {
            continue;
        }

        // The first failing use names its pass in the error.
        if (auto applied =
                apply_use(plan, scratch.histories[use.resource], use, use.pass, producers);
            !applied) {
            return unexpected(Error{pass.name + ": " + applied.error().message});
        }
    }

    return {};
}

void cull_unused(Plan& plan, std::span<const Pass> declarations, const Producers& producers) {
    const profiling::Zone timing("Cull unused graph passes");

    // Mark each opt-in work pass culled until a live consumer is found.
    for (unsigned index = 0; index < declarations.size(); ++index) {
        const auto& pass = declarations[index];

        plan.passes[index].culled = pass.kind == PassKind::Work && pass.cull_if_unused;
    }

    // Producers precede their consumers, so a single reverse walk propagates liveness to roots.
    auto edge = producers.rbegin();

    // Walk the passes from last to first; a live pass keeps its producers alive.
    for (unsigned index = static_cast<unsigned>(declarations.size()); index-- > 0;) {
        const bool culled = plan.passes[index].culled;

        plan.culled_passes += culled;

        // Visit the producer edges whose consumer is this pass.
        for (; edge != producers.rend() && edge->second == index; ++edge) {
            // Only a live consumer keeps its producer.
            if (!culled) {
                plan.passes[edge->first].culled = false;
            }
        }
    }
}

// An imported buffer that is already readable and never written in the graph has
// no range-specific barriers or dependencies. Its read offset can move within the allocation.
bool same_buffer_use(const BufferUse& cached, BufferUse current, const Plan* rebind) {
    current.buffer.owner = cached.buffer.owner;

    // An identical use matches without a rebind.
    if (cached == current) {
        return true;
    }

    // Otherwise only a read with the same buffer, state and size may move its offset.
    if (!rebind || cached.buffer != current.buffer || cached.state != current.state
        || current.state.access != Access::Read || cached.range.size != current.range.size) {
        return false;
    }

    const auto index = current.buffer.index;
    const auto& buffer = std::get<BufferDesc>(rebind->resources[index].description);

    // The moved range must fit the buffer, which must be readable on entry and never written.
    if (!buffer.defined || detail::writes(buffer.initial.access)
        || current.range.offset >= buffer.size
        || current.range.size > buffer.size - current.range.offset) {
        return false;
    }

    return std::ranges::none_of(rebind->declarations, [index](const Pass& pass) {
        return std::ranges::any_of(pass.buffers, [index](const BufferUse& use) {
            return use.buffer.index == index && detail::writes(use.state.access);
        });
    });
}

// A validated plan is reusable across recordings with equivalent declarations and entry states.
bool same_pass(const Pass& cached, const Pass& current, const Plan* rebind) {
    return cached.name == current.name && cached.kind == current.kind
           && cached.separate == current.separate && cached.execution == current.execution
           && cached.cull_if_unused == current.cull_if_unused
           && cached.compute_metadata_only == current.compute_metadata_only
           && cached.compute_indexed_storage == current.compute_indexed_storage
           && std::ranges::equal(
               cached.images,
               current.images,
               [](const auto& a, auto b) {
                   b.image.owner = a.image.owner;
                   return a == b;
               }
           )
           && std::ranges::equal(cached.buffers, current.buffers, [rebind](const auto& a, auto b) {
                  return same_buffer_use(a, b, rebind);
              });
}

// Compilation operates on canonical indices. Allocation keys have already done their
// job by coalescing aliases in the builder, so they cannot affect this comparison.
bool same_import_state(const Resource& cached, const Resource& current) {
    // Resources match only with the same name and the same kind, image or buffer.
    if (cached.name != current.name || cached.description.index() != current.description.index()) {
        return false;
    }

    // Images compare shape and entry state; buffers compare all but the allocation key.
    if (const auto* image = std::get_if<ImageDesc>(&cached.description)) {
        const auto& other = std::get<ImageDesc>(current.description);

        return std::tie(
                   image->mips,
                   image->layers,
                   image->aspects,
                   image->initial,
                   image->defined,
                   image->initial_ranges
               )
               == std::tie(
                   other.mips,
                   other.layers,
                   other.aspects,
                   other.initial,
                   other.defined,
                   other.initial_ranges
               );
    }

    auto buffer = std::get<BufferDesc>(cached.description);
    const auto& other = std::get<BufferDesc>(current.description);

    buffer.key = other.key;

    return buffer == other;
}

// Moves a cached plan onto `graph`'s allocation keys, owner and buffer ranges.
void rebind_plan(Plan& plan, const Graph& graph) {
    const auto imports = graph.resources();

    // Take the allocation keys of this recording's imports.
    for (std::size_t index = 0; index < imports.size(); ++index) {
        std::visit(
            [&](auto& desc) {
                using Description = std::remove_reference_t<decltype(desc)>;
                desc.key = std::get<Description>(imports[index].description).key;
            },
            plan.resources[index].description
        );
    }

    plan.owner = graph.owner();
    const auto passes = graph.passes();

    // Move the cached declarations onto this recording's owner and buffer ranges.
    for (std::size_t index = 0; index < passes.size(); ++index) {
        auto& pass = plan.declarations[index];

        // Image uses take the new owner; buffer uses are copied whole below.
        for (auto& image : pass.images) {
            image.image.owner = plan.owner;
        }

        std::ranges::copy(passes[index].buffers, pass.buffers.begin());
    }
}

// Copies each declared pass's name, kind and separation into `plan`; whether any pass may be
// culled, or the error of a pass declared out of place.
Result<bool> name_passes(std::span<const Pass> passes, Plan& plan) {
    bool exporting = false;
    bool can_cull = false;

    // Preserve the renderer's declared order while deriving resource-specific dependencies.
    for (unsigned index = 0; index < passes.size(); ++index) {
        const auto& pass = passes[index];

        // Exports are boundary contracts; later work would invalidate their advertised states.
        if (pass.name.empty() || (pass.kind != PassKind::Work && pass.kind != PassKind::Export)
            || (exporting && pass.kind != PassKind::Export)) {
            return unexpected(Error{"unnamed pass or work declared after resource exports"});
        }

        exporting = pass.kind == PassKind::Export;
        auto& planned = plan.passes[index];

        planned.name = pass.name;
        planned.kind = pass.kind;
        planned.separate = pass.separate;
        planned.culled = false;
        can_cull |= pass.kind == PassKind::Work && pass.cull_if_unused;
    }

    return can_cull;
}

// Fills `plan`'s owner, resources and pass slots from `graph`, keeping its declarations when
// `retention` asks.
void start_plan(Plan& plan, const Graph& graph, DeclarationRetention retention) {
    const auto imports = graph.resources();

    plan.owner = graph.owner();
    plan.culled_passes = 0;
    plan.resources.assign(imports.begin(), imports.end());
    plan.passes.resize(graph.passes().size());

    // Normal recording avoids copying diagnostic declarations on every subgraph compilation.
    if (retention == DeclarationRetention::Retain) {
        plan.declarations.assign(graph.passes().begin(), graph.passes().end());
    } else {
        plan.declarations.clear();
    }
}

// Culls the passes nothing uses and plans the barriers again without them.
Result<void> cull_and_replan(Plan& plan, std::span<const Pass> passes, CompileScratch& scratch) {
    cull_unused(plan, passes, scratch.producers);

    // Plan again without the culled passes.
    if (plan.culled_passes != 0) {
        return plan_barriers(plan, scratch, nullptr);
    }

    return {};
}

// Whether `plan`, cached, has the same passes and imports as `graph`; `rebind` compares only the
// imports' shapes and entry states.
bool plan_matches(const Plan* plan, const Graph& graph, bool rebind) {
    const Plan* rebound = rebind ? plan : nullptr;

    // Entry contents and layouts can change even when the allocations and passes are stable.
    return plan
           && std::ranges::equal(
               plan->declarations,
               graph.passes(),
               [rebound](const Pass& a, const Pass& b) { return same_pass(a, b, rebound); }
           )
           && std::ranges::equal(
               plan->resources, graph.resources(), [rebind](const Resource& a, const Resource& b) {
                   return rebind ? same_import_state(a, b)
                                 : a.name == b.name && a.description == b.description;
               }
           );
}

// Takes a matching cached plan for this recording: checks its handles are the graph's own, and
// gives a borrowed plan the graph's keys, owner and buffer ranges.
Result<void> claim_match(Plan& plan, const Graph& graph, bool rebind) {
    // A matching plan still needs this recording's handles to be its own.
    for (const auto& pass : graph.passes()) {
        // The first handle from another recording fails the lookup.
        if (auto owned = graph.validate_handles(pass); !owned) {
            return unexpected(owned.error());
        }
    }

    // A borrowed plan takes this recording's keys, owner and buffer ranges.
    if (rebind) {
        rebind_plan(plan, graph);
    }

    return {};
}
}  // namespace

Result<Plan> Graph::compile(DeclarationRetention retention) const {
    Plan plan;
    const auto compiled = compile_into(plan, retention);

    // A failed compile returns no plan.
    if (!compiled) {
        return unexpected(compiled.error());
    }

    return plan;
}

Result<void> Graph::compile_into(Plan& plan, DeclarationRetention retention) const {
    const profiling::Zone timing("Compile render graph");
    BreadcrumbScope operation{"graph compile"};

    // Dependencies and lifetimes use the same index width as public handles.
    if (m_passes.size() > std::numeric_limits<unsigned>::max()) {
        return unexpected(Error{"frame graph has too many passes"});
    }

    start_plan(plan, *this, retention);

    // Compilation invokes no recording callbacks. The scratch holds no bindings or plan data.
    thread_local CompileScratch scratch;
    const auto normalized = pass_uses(*this, plan, scratch);

    // Bad declarations stop the compile before any barrier is planned.
    if (!normalized) {
        return unexpected(normalized.error());
    }

    const auto named = name_passes(m_passes, plan);

    // A pass declared out of place stops the compile.
    if (!named) {
        return unexpected(named.error());
    }

    const bool can_cull = *named;

    // Validate the original graph even when some work will be discarded.
    scratch.producers.clear();
    const auto validated = plan_barriers(plan, scratch, can_cull ? &scratch.producers : nullptr);

    // A hazard or a read of unwritten contents fails the compile.
    if (!validated) {
        return unexpected(validated.error());
    }

    // Opt-in passes are culled only after the full graph has been checked.
    if (can_cull) {
        // Culled work contributes no barriers, dependencies or resource lifetimes.
        if (auto rebuilt = cull_and_replan(plan, m_passes, scratch); !rebuilt) {
            return rebuilt;
        }
    }

    operation.complete();

    return {};
}

PlanCache::PlanCache(std::size_t capacity) : m_entries(std::max<std::size_t>(capacity, 1)) {}

Result<std::shared_ptr<const Plan>> PlanCache::compile(const Graph& graph) {
    const auto result = find_or_compile(graph, Imports::Exact);

    // A failed compile publishes nothing.
    if (!result) {
        return unexpected(result.error());
    }

    auto& entry = **result;

    entry.shared = true;

    return std::shared_ptr<const Plan>(entry.plan);
}

Result<const Plan*> PlanCache::compile_borrowed(const Graph& graph, Imports imports) {
    const auto result = find_or_compile(graph, imports);

    // A failed compile lends nothing.
    if (!result) {
        return unexpected(result.error());
    }

    return (*result)->plan.get();
}

Result<PlanCache::Entry*> PlanCache::find_or_compile(const Graph& graph, Imports imports) {
    const profiling::Zone timing("Find validated graph plan");
    auto* oldest = &m_entries.front();

    // Look for a cached plan with the same passes and imports, tracking the oldest entry.
    for (auto& entry : m_entries) {
        // Keep the eviction candidate even when this entry cannot match.
        if (entry.last_used < oldest->last_used) {
            oldest = &entry;
        }

        const bool rebind = imports == Imports::Rebind && !entry.shared;

        // A miss leaves the entry intact while the search continues.
        if (!plan_matches(entry.plan.get(), graph, rebind)) {
            continue;
        }

        // A handle from another recording fails the lookup.
        if (auto claimed = claim_match(*entry.plan, graph, rebind); !claimed) {
            return unexpected(claimed.error());
        }

        const profiling::Zone reused("Reuse validated graph plan");

        entry.last_used = ++m_clock;
        return &entry;
    }

    // Compile into spare storage, so a failed compile leaves the cache as it was.
    if (!m_scratch) {
        m_scratch = std::make_shared<Plan>();
    }

    const auto compiled = graph.compile_into(*m_scratch, DeclarationRetention::Retain);

    // The oldest entry is kept when the compile fails.
    if (!compiled) {
        return unexpected(compiled.error());
    }

    // Keep old entries through failed compiles. Only storage that was exclusively borrowed can
    // be recycled after eviction because published plans may still have shared or weak owners.
    oldest->plan.swap(m_scratch);

    // A plan once handed out as shared may still be held, so it is not reused as scratch.
    if (oldest->shared) {
        m_scratch.reset();
    }

    oldest->shared = false;
    oldest->last_used = ++m_clock;

    return oldest;
}
}  // namespace openrac::renderer::graph
