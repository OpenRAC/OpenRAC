// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// Included inside vk_draw.cpp: native instance work shares its frame-slot owners.
constexpr unsigned kGpuSummaryAt = kGpuPageGroups + 5 * kGpuPageDraws;
constexpr unsigned kGpuSummaryWords = 4;
// A group record whose first word has this bit reads its candidates from the resident words
// (binding 3, GpuResident) at the rest of that word, not from the page's payload.
constexpr std::uint32_t kGpuResidentBit = 0x80000000u;
// A candidate's words: eight of bounds and visibility, then the packed instance data.
constexpr unsigned kGpuInstanceWords = 28;
constexpr unsigned kGpuInstanceBytes = kGpuInstanceWords * sizeof(std::uint32_t);
constexpr unsigned kGpuCandidateWords = 8 + kGpuInstanceWords;
// A view's words in the payload: six planes of four, 32 of PVS, the plane count and the flags.
constexpr unsigned kGpuViewWords = 58;
// Input words: a four-word header, four-word group records, then candidates
// containing eight bound/visibility words and twenty-eight instance words. Output
// arguments reserve kGpuPageGroups count words before five-word indexed draws.
using shader_sources::renderer_vulkan_draw_gpu_draw::kGpuCullSource;

// Makes the GPU draw engine's set and pipeline layouts; false when the device could not.
bool gpu_make_layouts(GpuEngine& engine) {
    // The page's input, output and arguments, and the resident words.
    std::array<VkDescriptorSetLayoutBinding, 4> bindings{};

    // Each binding a storage buffer of the compute stage.
    for (unsigned i = 0; i < 4; ++i) {
        bindings[i] =
            {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    }

    VkDescriptorSetLayoutCreateInfo sets{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};

    sets.bindingCount = 4;
    sets.pBindings = bindings.data();

    // Without the set layout there is no pipeline layout.
    if (!check(
            vkCreateDescriptorSetLayout(g->device, &sets, nullptr, &engine.set_layout),
            "GPU draw bindings"
        )) {
        return false;
    }

    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};

    layout.setLayoutCount = 1;
    layout.pSetLayouts = &engine.set_layout;
    return check(
        vkCreatePipelineLayout(g->device, &layout, nullptr, &engine.layout), "GPU draw layout"
    );
}

// The cull shader's source for `pass`: 0 compacts, 1 makes the arguments, 2 summarises.
std::string gpu_pass_source(unsigned pass) {
    std::string source(kGpuCullSource);

    // The compacting pass takes the source as it is.
    if (pass == 0) {
        return source;
    }

    const std::string defines = pass == 1 ? std::string("#define MAKE_ARGUMENTS 1\n")
                                          : "#define SUMMARIZE 1\n#define SUMMARY_AT "
                                                + std::to_string(kGpuSummaryAt) + "\n";

    source.insert(source.find('\n') + 1, defines);
    return source;
}

// The engine's pipeline `pass` makes: 0 compacts, 1 makes the arguments, 2 summarises.
VkPipeline* gpu_pass_pipeline(GpuEngine& engine, unsigned pass) {
    // The summary, the arguments, or the compaction.
    if (pass == 2) {
        return &engine.summary;
    }

    return pass == 1 ? &engine.arguments : &engine.compact;
}

// Compiles the cull shader for `pass` and makes its pipeline; false when it could not.
bool gpu_make_pass(GpuEngine& engine, unsigned pass) {
    const std::string source = gpu_pass_source(pass);
    std::string error;
    CompiledProgram compiled;

    // A shader that does not compile leaves the engine failed.
    if (!compile_program({}, {}, compiled, error, source)) {
        log::error("GPU instance shader: {}", error);
        return false;
    }

    VkShaderModuleCreateInfo module_info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};

    module_info.codeSize = compiled.compute.size() * sizeof(std::uint32_t);
    module_info.pCode = compiled.compute.data();
    VkShaderModule module = VK_NULL_HANDLE;

    // Without the module there is no pipeline.
    if (!check(
            vkCreateShaderModule(g->device, &module_info, nullptr, &module), "GPU instance shader"
        )) {
        return false;
    }

    VkComputePipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};

    pipeline.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipeline.stage.module = module;
    pipeline.stage.pName = "main";
    pipeline.layout = engine.layout;
    VkPipeline* result = gpu_pass_pipeline(engine, pass);
    const bool ok = check(
        timed_pipeline_creation([&] {
            return vkCreateComputePipelines(
                g->device, g->pipeline_cache, 1, &pipeline, nullptr, result
            );
        }),
        "GPU instance pipeline"
    );

    count_pipeline();
    vkDestroyShaderModule(g->device, module, nullptr);
    return ok;
}

bool gpu_make_engine() {
    auto& engine = g->gpu;

    // An engine that failed once is not tried again.
    if (engine.failed) {
        return false;
    }

    // Made already.
    if (engine.compact && engine.arguments && engine.summary) {
        return true;
    }

    engine.failed = true;

    // Without the layouts there are no pipelines.
    if (!gpu_make_layouts(engine)) {
        return false;
    }

    // The three passes' pipelines, each needed.
    for (unsigned pass = 0; pass < 3; ++pass) {
        // A pass that could not be made leaves the engine failed.
        if (!gpu_make_pass(engine, pass)) {
            return false;
        }
    }

    engine.failed = false;
    log::info("Vulkan GPU instance culling and indirect draws enabled");
    return true;
}

Chunk gpu_buffer(VkDeviceSize size, VkBufferUsageFlags usage, bool mapped) {
    Chunk result;
    result.size = size;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = usage;
    VmaAllocationCreateInfo allocation{};
    allocation.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    if (mapped) {
        allocation.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT
                           | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        allocation.requiredFlags =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    }
    VmaAllocationInfo got{};
    if (!check(
            vmaCreateBuffer(
                g->allocator, &info, &allocation, &result.buffer, &result.allocation, &got
            ),
            "GPU instance page"
        )) {
        throw std::runtime_error("cannot allocate GPU instance page");
    }
    result.mapped = static_cast<std::uint8_t*>(got.pMappedData);
    return result;
}

// GPUOpen VMA's readback pattern: random host access prefers cached memory.
// https://gpuopen-librariesandsdks.github.io/VulkanMemoryAllocator/html/usage_patterns.html
Chunk gpu_counter_readback() {
    Chunk result;
    result.size = VkDeviceSize{kGpuSummaryWords} * 4;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = result.size;
    info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VmaAllocationCreateInfo allocation{};
    allocation.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
    allocation.flags =
        VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    allocation.requiredFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    allocation.preferredFlags = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    VmaAllocationInfo got{};
    if (!check(
            vmaCreateBuffer(
                g->allocator, &info, &allocation, &result.buffer, &result.allocation, &got
            ),
            "GPU counter readback"
        )) {
        throw std::runtime_error("cannot allocate GPU counter readback");
    }
    result.mapped = static_cast<std::uint8_t*>(got.pMappedData);
    return result;
}

void gpu_reset(Frame& f) {
    f.gpu.used = 0;
    f.gpu.recording = 0;
    f.gpu.counters = false;
    f.gpu.resident = VK_NULL_HANDLE;
    for (auto& page : f.gpu.pages) {
        page.groups.clear();
        page.commands.clear();
        page.payload.clear();
        page.instances = 0;
        page.descriptors = VK_NULL_HANDLE;
    }
}

// Returns the page a batch of `count` instances and `words` payload words goes into: the
// recording's last page, or a new one when that is full (a page referenced by recorded draws is
// never grown or moved).
GpuPage& gpu_page_for(unsigned count, unsigned words) {
    auto& work = frame().gpu;
    // The page's header, group records, commands and summary are 4 words each beside the payload.
    auto fits = [&](const GpuPage& page) {
        return page.instances + count <= kGpuPageInstances && page.groups.size() < kGpuPageGroups
               && (page.payload.size() + words + 4 * (page.groups.size() + 1)
                   + std::size_t{4} * kGpuPageDraws + 4)
                          * 4
                      <= kGpuInputBytes;
    };

    // The last page is full, or there is none yet in this recording.
    if (!work.used || !fits(work.pages[work.used - 1])) {
        // Every page of the slot is in use: one more, kept for the slot's later recordings.
        if (work.used == work.pages.size()) {
            work.pages.emplace_back();
            auto& page = work.pages.back();
            page.input = gpu_buffer(kGpuInputBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
            page.output = gpu_buffer(
                VkDeviceSize(kGpuPageInstances) * kGpuInstanceBytes,
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                false
            );
            page.arguments = gpu_buffer(
                VkDeviceSize(kGpuSummaryAt + kGpuSummaryWords) * 4,
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT
                    | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                false
            );
        }

        ++work.used;
    }

    return work.pages[work.used - 1];
}

// Appends `view` to `page`'s payload, as the culling reads it (kGpuViewWords words); returns
// the word where it starts.
unsigned gpu_write_view(GpuPage& page, const renderer::GpuCullView& view) {
    constexpr unsigned kPvsAt = 24;  // after the six planes of four words
    const auto view_at = static_cast<unsigned>(page.payload.size());
    page.payload.resize(page.payload.size() + kGpuViewWords);
    std::memcpy(page.payload.data() + view_at, view.planes.data(), sizeof(view.planes));
    std::memcpy(page.payload.data() + view_at + kPvsAt, view.pvs.data(), sizeof(view.pvs));
    page.payload[view_at + kGpuViewWords - 2] = view.plane_count;
    page.payload[view_at + kGpuViewWords - 1] =
        (view.use_pvs ? 1u : 0u) | (view.bypass_ui ? 2u : 0u);
    return view_at;
}

// Makes sure this recording's culling can read the resident words from device memory: when they
// changed since their last copy, a new copy is staged through the ring into the upload command
// buffer, and the old one goes when the frames that read it have retired. False when this
// recording already reads an older copy (its pages bind one resident buffer).
bool gpu_resident_ready() {
    auto& resident = g->gpu.resident;
    auto& work = frame().gpu;

    // Changed since the copy: a new one, unless this recording's pages read the old one.
    if (resident.dirty) {
        // The batches already made this recording read the old copy: the rest take the payload.
        if (work.resident != VK_NULL_HANDLE) {
            return false;
        }

        const VkDeviceSize bytes = VkDeviceSize(resident.words.size()) * 4;
        const Slice staged = ring_copy(resident.words.data(), bytes);

        // No staging: the per-frame copy draws this frame, and the upload is tried again.
        if (staged.data == nullptr) {
            return false;
        }

        const Chunk copy = gpu_buffer(
            bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false
        );
        const VkCommandBuffer cmd = upload_cmd();
        const VkBufferCopy region{staged.offset, 0, bytes};
        GraphImmediateWork::copy_buffer(
            cmd, {staged.buffer, 0, staged.offset + bytes}, {copy.buffer, 0, copy.size}, region
        );
        // The culling dispatches, recorded later into the same command buffer, read the copy.
        VkMemoryBarrier written{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        written.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        written.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        NativeCommandEncoder{cmd}.pipeline_barrier(
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0,
            1,
            &written,
            0,
            nullptr,
            0,
            nullptr
        );
        count_barrier(
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, "cull inputs"
        );

        // An older copy is read by frames still in flight: it goes when this slot retires.
        if (resident.buffer.buffer != VK_NULL_HANDLE) {
            defer([old = resident.buffer] {
                vmaDestroyBuffer(g->allocator, old.buffer, old.allocation);
            });
        }

        resident.buffer = copy;
        resident.dirty = false;
    }

    work.resident = resident.buffer.buffer;
    return true;
}

// A batch of the registered instances of buffer `name` against `view`: only the view and a group
// record go into the page. Empty when the buffer is not registered, was written since, holds
// another count, or the resident words cannot be read this recording: the caller copies then.
renderer::GpuInstanceBatch gpu_resident_batch(
    unsigned name, const Buffer& source, unsigned count, const renderer::GpuCullView& view
) {
    const auto& groups = g->gpu.resident.groups;
    const auto found = groups.find(name);

    // Not registered, or not as it is now.
    if (found == groups.end() || found->second.version != source.version
        || found->second.count != count) {
        return {};
    }

    // Its words are not readable this recording.
    if (!gpu_resident_ready()) {
        return {};
    }

    auto& page = gpu_page_for(count, kGpuViewWords);
    const unsigned view_at = gpu_write_view(page, view);
    const auto group = static_cast<unsigned>(page.groups.size());
    page.groups.push_back({found->second.first | kGpuResidentBit, page.instances, count, view_at});
    page.instances += count;
    // Only the view is written into the page's payload, in its 32-bit words.
    g->submission.gpu_payload_bytes += std::uint64_t{kGpuViewWords} * 4;
    ++g->gpu.batches;
    g->gpu.candidates += count;
    return {g->recording, frame().gpu.used - 1, group};
}

renderer::GpuInstanceBatch gpu_make_batch(
    unsigned buffer,
    std::span<const renderer::GpuCullBounds> bounds,
    const renderer::GpuCullView& view
) {
    if (!gpu_driven_active() || bounds.empty()) {
        return {};
    }
    prepare_frame();
    auto* source = g->buffers.find(buffer);
    const auto count = static_cast<unsigned>(bounds.size());
    if (!source || count > kGpuPageInstances
        || source->data.size() != bounds.size() * kGpuInstanceBytes) {
        throw std::runtime_error("invalid GPU instance source");
    }

    // Registered static instances: the view and a group record only (gpu-resident-instances).
    if (renderer::render_opt::enabled(renderer::render_opt::Opt::GpuResidentInstances)) {
        // The resident path took it; otherwise the instances are copied below, as before.
        if (const auto batch = gpu_resident_batch(buffer, *source, count, view)) {
            return batch;
        }
    }

    auto& work = frame().gpu;
    auto& page = gpu_page_for(count, kGpuViewWords + count * kGpuCandidateWords);
    const unsigned view_at = gpu_write_view(page, view);
    const auto first = static_cast<unsigned>(page.payload.size());
    page.payload.resize(page.payload.size() + std::size_t{count} * kGpuCandidateWords);

    // Each candidate: its bounds, then its instance data.
    for (unsigned i = 0; i < count; ++i) {
        std::uint32_t* at = page.payload.data() + first + std::size_t{i} * kGpuCandidateWords;

        std::memcpy(at, &bounds[i], sizeof(bounds[i]));
        std::memcpy(
            at + 8, source->data.data() + std::size_t{i} * kGpuInstanceBytes, kGpuInstanceBytes
        );
    }
    const auto group = static_cast<unsigned>(page.groups.size());
    page.groups.push_back({first, page.instances, count, view_at});
    page.instances += count;
    // The view and the instances written into the page's payload, in its 32-bit words.
    g->submission.gpu_payload_bytes += std::uint64_t{page.payload.size() - view_at} * 4;
    ++g->gpu.batches;
    g->gpu.candidates += count;
    return {g->recording, work.used - 1, group};
}

// Packs the resident groups together again, the unused words dropped, so that the words stay
// bounded.
void gpu_pack_resident(GpuResident& resident) {
    std::vector<std::uint32_t> packed;

    packed.reserve(resident.words.size() - resident.unused);

    // Each group's words moved to the end of the packed ones.
    for (auto& [name, held] : resident.groups) {
        const auto from = resident.words.begin() + held.first;

        held.first = static_cast<std::uint32_t>(packed.size());
        packed.insert(packed.end(), from, from + std::ptrdiff_t{held.room} * kGpuCandidateWords);
    }

    resident.words = std::move(packed);
    resident.unused = 0;
    resident.dirty = true;
}

// The first resident word for `count` instances of `buffer`, with the instances there is room for
// in `room`: its own words while they have room, else new ones at the end, the old ones left
// unused. Empty when the culling could not name the words.
std::optional<std::size_t> gpu_resident_place(
    GpuResident& resident, unsigned buffer, unsigned count, std::uint32_t& room
) {
    const auto known = resident.groups.find(buffer);

    // Registered again (a static layer grouped anew, LevelScene::choose_scenery): into its own
    // words while they have room.
    if (known != resident.groups.end() && known->second.room >= count) {
        room = known->second.room;
        return known->second.first;
    }

    // The old words are left unused.
    if (known != resident.groups.end()) {
        resident.unused += std::size_t{known->second.room} * kGpuCandidateWords;
        resident.groups.erase(known);
    }

    // Mostly unused: the groups packed together again, so that the words stay bounded.
    if (resident.unused > resident.words.size() / 2) {
        gpu_pack_resident(resident);
    }

    const std::size_t first = resident.words.size();

    // The culling names a resident word with 31 bits.
    if (first + std::size_t{count} * kGpuCandidateWords >= kGpuResidentBit) {
        return std::nullopt;
    }

    resident.words.resize(first + std::size_t{count} * kGpuCandidateWords);
    room = count;
    return first;
}

bool gpu_register(unsigned buffer, std::span<const renderer::GpuCullBounds> bounds) {
    // Nothing culls on the GPU, or nothing to register.
    if (!gpu_driven_active() || bounds.empty()) {
        return false;
    }

    const Buffer* source = g->buffers.find(buffer);
    const auto count = static_cast<unsigned>(bounds.size());

    // A batch of it must fit a page, and the buffer must hold one instance per bound.
    if (source == nullptr || count > kGpuPageInstances
        || source->data.size() != bounds.size() * kGpuInstanceBytes) {
        return false;
    }

    auto& resident = g->gpu.resident;
    std::uint32_t room = count;
    const std::optional<std::size_t> place = gpu_resident_place(resident, buffer, count, room);

    // No word the culling can name.
    if (!place) {
        return false;
    }

    const std::size_t first = *place;
    constexpr std::size_t kBoundsWords = sizeof(renderer::GpuCullBounds) / 4;

    // Each instance as a candidate of the payload is laid out: its bounds, then its data.
    for (unsigned i = 0; i < count; ++i) {
        std::uint32_t* at = resident.words.data() + first + std::size_t{i} * kGpuCandidateWords;

        std::memcpy(at, &bounds[i], sizeof(bounds[i]));
        std::memcpy(
            at + kBoundsWords,
            source->data.data() + std::size_t{i} * kGpuInstanceBytes,
            (kGpuCandidateWords - kBoundsWords) * 4
        );
    }

    resident.groups[buffer] = {static_cast<std::uint32_t>(first), count, room, source->version};
    resident.dirty = true;
    return true;
}

void gpu_release_resident() {
    auto& resident = g->gpu.resident;

    // The copy may be read by frames in flight: it goes when the recording slot retires.
    if (resident.buffer.buffer != VK_NULL_HANDLE) {
        defer([old = resident.buffer] {
            vmaDestroyBuffer(g->allocator, old.buffer, old.allocation);
        });
    }

    resident = GpuResident{};
}

bool gpu_submit_draw(
    renderer::GpuInstanceBatch batch,
    unsigned first,
    unsigned count,
    bool short_indices,
    int base_vertex
) {
    prepare_frame();
    if (!batch || batch.recording != g->recording || batch.page >= frame().gpu.used) {
        return false;
    }
    auto& page = frame().gpu.pages[batch.page];
    if (batch.group >= page.groups.size() || !count) {
        return false;
    }
    if (page.commands.size() >= kGpuPageDraws) {
        throw std::runtime_error("GPU indirect page command capacity exceeded");
    }
    const auto command = static_cast<unsigned>(page.commands.size());
    page.commands.push_back({count, first, batch.group, static_cast<std::uint32_t>(base_vertex)});
    stats::count(stats::Counter::DrawCalls);
    stats::count(stats::Counter::Triangles, std::uint64_t(count / 3) * page.groups[batch.group][2]);
    draw(
        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        static_cast<int>(count),
        1,
        true,
        short_indices ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32,
        std::uintptr_t(first) * (short_indices ? 2 : 4),
        base_vertex,
        &page,
        command
    );
    ++g->gpu.indirect;
    return true;
}

bool gpu_submit_ranges(
    renderer::GpuInstanceBatch batch, std::span<const renderer::GpuIndexRange> ranges
) {
    prepare_frame();
    if (!batch || batch.recording != g->recording || batch.page >= frame().gpu.used
        || ranges.empty()) {
        return false;
    }
    auto& page = frame().gpu.pages[batch.page];
    if (std::any_of(ranges.begin(), ranges.end(), [&](auto range) {
            return range.count == 0 || range.group >= page.groups.size();
        })) {
        return false;
    }
    if (!g->features.multiDrawIndirect
        || ranges.size() > g->properties.limits.maxDrawIndirectCount) {
        for (const auto range : ranges) {
            batch.group = range.group;
            if (!gpu_submit_draw(batch, range.first, range.count)) {
                return false;
            }
        }
        return true;
    }
    if (page.commands.size() + ranges.size() > kGpuPageDraws) {
        throw std::runtime_error("GPU indirect page command capacity exceeded");
    }
    const auto first = static_cast<unsigned>(page.commands.size());
    for (const auto range : ranges) {
        page.commands.push_back({range.count, range.first, range.group, 0});
        stats::count(stats::Counter::DrawCalls);
        stats::count(
            stats::Counter::Triangles, std::uint64_t(range.count / 3) * page.groups[range.group][2]
        );
    }
    draw(
        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
        static_cast<int>(ranges.front().count),
        1,
        true,
        VK_INDEX_TYPE_UINT32,
        std::uintptr_t(ranges.front().first) * 4,
        0,
        &page,
        first,
        0,
        static_cast<unsigned>(ranges.size())
    );
    g->gpu.indirect += ranges.size();
    return true;
}

namespace {

// The stage, layout and accesses a page plan's uses name.
constexpr auto kGpuCompute = renderer::graph::Stage::ComputeShader;
constexpr auto kGpuLayout = renderer::graph::Layout::Buffer;
constexpr auto kGpuRead = renderer::graph::Access::Read;
constexpr auto kGpuWrite = renderer::graph::Access::Write;
// The summary's words in the arguments buffer.
constexpr renderer::graph::BufferRange kGpuSummary{
    kGpuSummaryAt * sizeof(std::uint32_t), kGpuSummaryWords * sizeof(std::uint32_t)
};

// The ranges of a page's arguments buffer its plan's passes use.
struct GpuArgumentRanges {
    renderer::graph::BufferRange counts;  // The visible counts, one per group.
    renderer::graph::BufferRange draws;   // The indirect draws.
};

// Adds to `builder` the passes that summarise a page's draws into its counter readback, which it
// imports; returns the readback's handle.
Result<renderer::graph::BufferHandle> gpu_counter_passes(
    renderer::graph::Graph& builder,
    const GpuPage& page,
    renderer::graph::BufferHandle arguments,
    const GpuArgumentRanges& ranges
) {
    namespace graph = renderer::graph;
    const auto output = builder.import_buffer(
        "GPU counter readback",
        {{std::bit_cast<std::uint64_t>(page.readback.buffer), 1}, page.readback.size}
    );

    // Without the readback there is nothing to copy the counters into.
    if (!output) {
        return unexpected(output.error());
    }

    builder.add_pass(
        {"summarize indirect draws",
         {},
         {{arguments, ranges.counts, {kGpuCompute, kGpuRead, kGpuLayout}},
          {arguments, ranges.draws, {kGpuCompute, kGpuRead, kGpuLayout}},
          {arguments, kGpuSummary, {kGpuCompute, kGpuWrite, kGpuLayout}}}}
    );
    builder.add_pass(
        {"copy indirect counters",
         {},
         {{arguments, kGpuSummary, {graph::Stage::Transfer, kGpuRead, kGpuLayout}},
          {*output, {0, kGpuSummary.size}, {graph::Stage::Transfer, kGpuWrite, kGpuLayout}}}}
    );
    return *output;
}

// A page plan's imported buffers and the ranges its passes use.
struct GpuPageBuffers {
    renderer::graph::BufferHandle instances;  // The visible instances.
    renderer::graph::BufferHandle arguments;  // The indirect arguments.
    renderer::graph::BufferRange visible;     // The whole of the visible instances.
    GpuArgumentRanges ranges;                 // The arguments' counts and draws.
};

// Adds to `builder` the compaction and argument passes of a page.
void gpu_compute_passes(renderer::graph::Graph& builder, const GpuPageBuffers& b) {
    builder.add_pass(
        {"compact visible instances",
         {},
         {{b.instances, b.visible, {kGpuCompute, kGpuWrite, kGpuLayout}},
          {b.arguments, b.ranges.counts, {kGpuCompute, kGpuWrite, kGpuLayout}}}}
    );
    builder.add_pass(
        {"generate indirect draws",
         {},
         {{b.arguments, b.ranges.counts, {kGpuCompute, kGpuRead, kGpuLayout}},
          {b.arguments, b.ranges.draws, {kGpuCompute, kGpuWrite, kGpuLayout}}}}
    );
}

// Adds to `builder` the passes that hand a page's draws, and its counters in `readback` when
// there is one, to their readers.
void gpu_consume_passes(
    renderer::graph::Graph& builder,
    const GpuPageBuffers& b,
    std::optional<renderer::graph::BufferHandle> readback
) {
    namespace graph = renderer::graph;

    builder.add_pass(
        {"consume indirect draws",
         {},
         {{b.instances, b.visible, {graph::Stage::VertexInput, kGpuRead, kGpuLayout}},
          {b.arguments, b.ranges.draws, {graph::Stage::DrawIndirect, kGpuRead, kGpuLayout}}},
         graph::PassKind::Export}
    );

    // The host reads the counters once the frame is done.
    if (readback) {
        builder.add_pass(
            {"consume indirect counters",
             {},
             {{*readback, {0, kGpuSummary.size}, {graph::Stage::Host, kGpuRead, kGpuLayout}}},
             graph::PassKind::Export}
        );
    }
}

// The upload command buffer produces these ranges before the main command buffer draws them.
Result<renderer::graph::Plan> gpu_page_plan(const GpuPage& page, bool counters) {
    namespace graph = renderer::graph;
    graph::Graph builder;
    const auto instances = builder.import_buffer(
        "visible instances",
        {{std::bit_cast<std::uint64_t>(page.output.buffer), 1}, page.output.size}
    );
    const auto arguments = builder.import_buffer(
        "indirect arguments",
        {{std::bit_cast<std::uint64_t>(page.arguments.buffer), 1}, page.arguments.size}
    );

    // Both frame-slot allocations must exist before the visibility dispatch.
    if (!instances || !arguments) {
        return unexpected(!instances ? instances.error() : arguments.error());
    }

    // 112 bytes per candidate. The draws read only the prefix their counts give, but they bind the
    // whole buffer and the cull writes through a whole-buffer binding, so the barrier covers it
    // all.
    const GpuPageBuffers buffers{
        *instances,
        *arguments,
        {0, page.output.size},
        {{0, page.groups.size() * sizeof(std::uint32_t)}, page.indirect_range()}
    };
    std::optional<graph::BufferHandle> readback;

    gpu_compute_passes(builder, buffers);

    // With counters on, the draws are summarised and copied back.
    if (counters) {
        const auto output = gpu_counter_passes(builder, page, *arguments, buffers.ranges);

        // Without the readback the plan cannot be made.
        if (!output) {
            return unexpected(output.error());
        }

        readback = *output;
    }

    gpu_consume_passes(builder, buffers, readback);
    return builder.compile(graph::DeclarationRetention::Retain);
}

// Records into `command` the dispatch of pass `pass` of a page's plan, `groups` workgroups wide,
// with the pass's pipeline and bindings.
void gpu_page_dispatch(
    VkCommandBuffer command, const renderer::graph::Plan& plan, unsigned pass, unsigned groups
) {
    // The frame-slot descriptor set is fixed before this plan is built.
    const GraphPipelineScope pipeline_pass{plan.declarations[pass], {}, plan.passes[pass], command};
    record_pipeline_command(command, renderer::graph::Dispatch{{groups, 1, 1}});
}

// The stages of the passes from `pass` on that read the part of resource `resource` in `range`.
renderer::graph::Stage gpu_later_readers(
    const renderer::graph::Plan& plan,
    unsigned pass,
    unsigned resource,
    const renderer::graph::BufferRange& range
) {
    namespace graph = renderer::graph;
    auto readers = graph::Stage::None;

    // Each later pass's buffer uses.
    for (const auto& declaration : std::span(plan.declarations).subspan(pass)) {
        // A read of an overlapping part of the same buffer.
        for (const auto& use : declaration.buffers) {
            // Only reads that overlap count.
            if (use.buffer.index == resource && use.state.access == graph::Access::Read
                && use.range.offset < range.offset + range.size
                && range.offset < use.range.offset + use.range.size) {
                readers = readers | use.state.stages;
            }
        }
    }

    return readers;
}

// Emits the page plan's barriers on upload, before the already recorded main draws execute.
void gpu_page_barriers(VkCommandBuffer command, const renderer::graph::Plan& plan, unsigned pass) {
    namespace graph = renderer::graph;
    // Each page phase touches at most two contiguous output ranges.
    std::array<VkBufferMemoryBarrier, 2> barriers{};
    const auto& transitions = plan.passes[pass].barriers;

    // More would not fit the barrier array.
    if (transitions.size() > barriers.size()) {
        throw std::runtime_error("GPU page has too many buffer transitions");
    }

    VkPipelineStageFlags source = 0;
    VkPipelineStageFlags destination = 0;
    unsigned count = 0;

    // One buffer barrier per transition.
    for (auto transition : transitions) {
        const auto& resource =
            std::get<graph::BufferDesc>(plan.resources[transition.resource].description);

        // The counter copy reads a disjoint tail of the indirect buffer. Keep its transfer stage
        // out of the barriers for the visible counts and draw arguments.
        if (transition.after.access == graph::Access::Read) {
            transition.after.stages = gpu_later_readers(
                plan, pass, transition.resource, std::get<graph::BufferRange>(transition.range)
            );
        }

        barriers[count++] =
            graph_buffer_barrier(transition, std::bit_cast<VkBuffer>(resource.key.identity));
        source |= graph_buffer_source_stages(transition);
        destination |= stages_of(transition.after.stages);
    }

    // A page phase needs one barrier command even when it exports both output buffers.
    if (count != 0) {
        NativeCommandEncoder{command}.pipeline_barrier(
            source, destination, 0, 0, nullptr, count, barriers.data(), 0, nullptr
        );
        count_barrier(source, destination, "cull outputs");
    }
}
}  // namespace

namespace {

// Writes a page's header, group records, commands and payload into its mapped input; returns
// the word where its payload starts.
unsigned gpu_write_page_input(GpuPage& page) {
    const auto groups = static_cast<unsigned>(page.groups.size());
    const auto commands = static_cast<unsigned>(page.commands.size());
    const unsigned command_at = 4 + groups * 4;
    const unsigned payload_at = command_at + commands * 4;
    auto* input = reinterpret_cast<std::uint32_t*>(page.input.mapped);

    input[0] = groups;
    input[1] = commands;
    input[2] = command_at;
    input[3] = 0;

    // Each group record, its words moved past the commands.
    for (unsigned n = 0; n < groups; ++n) {
        auto group = page.groups[n];

        // A resident group's candidates are in the resident words, not after the commands.
        if ((group[0] & kGpuResidentBit) == 0) {
            group[0] += payload_at;
        }

        group[3] += payload_at;
        std::memcpy(input + 4 + std::size_t{n} * 4, group.data(), 16);
    }

    std::memcpy(input + command_at, page.commands.data(), std::size_t{commands} * 16);
    std::memcpy(input + payload_at, page.payload.data(), page.payload.size() * 4);
    return payload_at;
}

// Allocates a page's descriptor set, writes its four buffers and binds it into `cmd`.
void gpu_bind_page_descriptors(VkCommandBuffer cmd, const GpuFrame& work, GpuPage& page) {
    page.descriptors = allocate_set(g->gpu.set_layout);

    // Without a set the page cannot be culled.
    if (!page.descriptors) {
        throw std::runtime_error("cannot allocate GPU draw descriptors");
    }

    // Binding 3, the resident words, is the input page again where none are read.
    const VkDescriptorBufferInfo resident =
        work.resident != VK_NULL_HANDLE
            ? VkDescriptorBufferInfo{work.resident, 0, VK_WHOLE_SIZE}
            : VkDescriptorBufferInfo{page.input.buffer, 0, page.input.size};
    const std::array<VkDescriptorBufferInfo, 4> buffers = {{
        {page.input.buffer, 0, page.input.size},
        {page.output.buffer, 0, page.output.size},
        {page.arguments.buffer, 0, page.arguments.size},
        resident,
    }};
    std::array<VkWriteDescriptorSet, 4> writes{};

    // One storage buffer per binding.
    for (unsigned n = 0; n < 4; ++n) {
        writes[n] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[n].dstSet = page.descriptors;
        writes[n].dstBinding = n;
        writes[n].descriptorCount = 1;
        writes[n].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[n].pBufferInfo = &buffers[n];
    }

    vkUpdateDescriptorSets(g->device, 4, writes.data(), 0, nullptr);
    g->submission.descriptor_writes += writes.size();
    NativeCommandEncoder{cmd}.bind_descriptor_sets(
        VK_PIPELINE_BIND_POINT_COMPUTE, g->gpu.layout, 0, 1, &page.descriptors, 0, nullptr
    );
    count_command(Command::BindDescriptors);
}

// Records into `cmd` the summary of a page's draws and its copy into the counter readback.
void gpu_record_counters(
    VkCommandBuffer cmd, const GpuPage& page, const renderer::graph::Plan& plan
) {
    NativeCommandEncoder{cmd}.bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, g->gpu.summary);
    count_command(Command::BindPipeline);
    gpu_page_dispatch(cmd, plan, 2, 1);
    count_command(Command::Dispatch);
    // Draw visibility and the counter transfer cover disjoint output ranges.
    gpu_page_barriers(cmd, plan, 4);
    gpu_page_barriers(cmd, plan, 3);

    // The copy inside its pass's scope.
    {
        const GraphPipelineScope pass{plan.declarations[3], {}, plan.passes[3], cmd};
        const VkBufferCopy region{
            VkDeviceSize{kGpuSummaryAt} * 4, 0, VkDeviceSize{kGpuSummaryWords} * 4
        };

        NativeCommandEncoder{cmd}
            .copy_buffer(page.arguments.buffer, page.readback.buffer, 1, &region);
        count_command(Command::Copy);
    }

    gpu_page_barriers(cmd, plan, 5);
    ++g->submission.gpu_counter_dispatches;
    ++g->submission.gpu_counter_copies;
}

// Records into `cmd` the culling of one page: its input written, its set bound, and its
// compaction, arguments and, with counters, summary dispatches.
void gpu_record_page(VkCommandBuffer cmd, GpuFrame& work, GpuPage& page) {
    const auto groups = static_cast<unsigned>(page.groups.size());
    const auto commands = static_cast<unsigned>(page.commands.size());
    const unsigned payload_at = gpu_write_page_input(page);

    // The header, groups, commands and payload written into the mapped page.
    g->submission.gpu_payload_bytes += std::uint64_t{payload_at} * 4 + page.payload.size() * 4;
    gpu_bind_page_descriptors(cmd, work, page);

    // The readback is made on the first page that counts.
    if (work.counters && !page.readback.buffer) {
        page.readback = gpu_counter_readback();
    }

    const auto plan = gpu_page_plan(page, work.counters);

    // Reject invalid ranges before either compute kernel writes the page.
    if (!plan) {
        throw std::runtime_error(plan.error().message);
    }

    NativeCommandEncoder{cmd}.bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, g->gpu.compact);
    count_command(Command::BindPipeline);
    gpu_page_dispatch(cmd, *plan, 0, groups);
    count_command(Command::Dispatch);
    gpu_page_barriers(cmd, *plan, 1);
    NativeCommandEncoder{cmd}.bind_pipeline(VK_PIPELINE_BIND_POINT_COMPUTE, g->gpu.arguments);
    count_command(Command::BindPipeline);
    gpu_page_dispatch(cmd, *plan, 1, (commands + 63) / 64);
    count_command(Command::Dispatch);
    gpu_page_barriers(cmd, *plan, 2);

    // With counters on, the draws are summarised and copied back.
    if (work.counters) {
        gpu_record_counters(cmd, page, *plan);
    }
}

}  // namespace

void gpu_record() {
    auto& work = frame().gpu;
    // Empty recordings publish zero totals too, rather than retaining a stale scene.
    work.recording = g->recording;
    work.counters = stats::enabled();

    // Without counters nothing older is reported.
    if (!work.counters) {
        g->gpu.completed = {};
        g->gpu.counter_floor = work.recording;
    }

    // No page was used this recording.
    if (!work.used) {
        return;
    }

    g->gpu.timing_upload = true;

    // The pages' culling, timed together.
    {
        const stats::Scope timing("GPU instance visibility", stats::kGpu);
        const auto cmd = upload_cmd();

        // Each used page with commands.
        for (unsigned i = 0; i < work.used; ++i) {
            auto& page = work.pages[i];

            // A page with no draws has nothing to cull.
            if (page.commands.empty()) {
                continue;
            }

            gpu_record_page(cmd, work, page);
        }
    }

    g->gpu.timing_upload = false;
}

void gpu_results(Frame& f) {
    if (!stats::enabled()) {
        g->gpu.completed = {};
        return;
    }
    if (!f.gpu.counters || !f.gpu.recording || f.gpu.reported == f.gpu.recording) {
        return;
    }
    // Called at existing retirement/readback boundaries only. Never introduce a
    // counter-specific wait, and never let an older slot replace a newer flush.
    if (!f.submitted || vkGetFenceStatus(g->device, f.fence) != VK_SUCCESS) {
        return;
    }
    f.gpu.reported = f.gpu.recording;
    if (f.gpu.recording <= g->gpu.completed.recording || f.gpu.recording <= g->gpu.counter_floor) {
        return;
    }
    GpuDrawCounters result;
    result.recording = f.gpu.recording;
    for (unsigned i = 0; i < f.gpu.used; ++i) {
        const auto& page = f.gpu.pages[i];
        if (page.commands.empty()) {
            continue;
        }
        std::array<std::uint32_t, kGpuSummaryWords> summary{};
        check(
            vmaInvalidateAllocation(g->allocator, page.readback.allocation, 0, VK_WHOLE_SIZE),
            "invalidate GPU counters"
        );
        std::memcpy(summary.data(), page.readback.mapped, sizeof(summary));
        result.readback_bytes += sizeof(summary);
        result.visible_instances += summary[0];
        result.draws += summary[1];
        result.triangles += std::uint64_t(summary[2]) | (std::uint64_t(summary[3]) << 32);
    }
    g->gpu.completed = result;
}

namespace {

// Destroys the buffers of a frame slot's pages and forgets the pages.
void gpu_release_pages(GpuFrame& work) {
    // Each page's four buffers.
    for (auto& page : work.pages) {
        // Each buffer that was made.
        for (auto* buffer : {&page.input, &page.output, &page.arguments, &page.readback}) {
            // A buffer never made has nothing to destroy.
            if (buffer->buffer) {
                vmaDestroyBuffer(g->allocator, buffer->buffer, buffer->allocation);
            }
        }
    }

    work.pages.clear();
}

}  // namespace

void gpu_release() {
    // Each frame slot's pages.
    for (auto& slot : g->frames) {
        gpu_release_pages(slot.gpu);
    }

    // The resident words' copy, when there is one.
    if (g->gpu.resident.buffer.buffer) {
        vmaDestroyBuffer(
            g->allocator, g->gpu.resident.buffer.buffer, g->gpu.resident.buffer.allocation
        );
    }

    g->gpu.resident = GpuResident{};
    vkDestroyPipeline(g->device, g->gpu.compact, nullptr);
    vkDestroyPipeline(g->device, g->gpu.arguments, nullptr);
    vkDestroyPipeline(g->device, g->gpu.summary, nullptr);
    vkDestroyPipelineLayout(g->device, g->gpu.layout, nullptr);
    vkDestroyDescriptorSetLayout(g->device, g->gpu.set_layout, nullptr);
}
