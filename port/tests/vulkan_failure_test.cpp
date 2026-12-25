// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Injects driver failures into a tiny offscreen Vulkan context; no retail assets are needed.
// Failed submissions must never wait, allocation retries must be bounded, and invalid sizes
// must leave existing resources intact. Vulkan entry points are restored before teardown.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "common/breadcrumbs.h"
#include "polaris/backends/vulkan/graph/graph_execution.h"
#include "polaris/backends/vulkan/graph/temporal_graph.h"
#include "polaris/backends/vulkan/passes/native_compute.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/core/frame/frame_record.h"
#include "polaris/core/framebuffer.h"
#include "polaris/core/renderer.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/core/shader.h"
#include "polaris/features/direct/direct.h"
#include "polaris/features/effects/screen_effect.h"
#include "polaris/gpu/allocation_retry.h"
#include "polaris/gpu/draw.h"
#include "tests/check.h"
#include "tests/gl_calls/gl_calls.h"
#include "tests/graph_fixture.h"

namespace {

namespace vk = openrac::vk;
namespace detail = openrac::vk::detail;
namespace render_opt = openrac::renderer::render_opt;
using namespace openrac::gl;

// Restores the overridden driver entry point or tracked state before resource teardown.
template <typename Function>
class FunctionOverride {
public:
    FunctionOverride(Function& target, Function replacement)
        : m_target(target),
          m_original(std::exchange(target, replacement)) {}

    ~FunctionOverride() { m_target = m_original; }

    FunctionOverride(const FunctionOverride&) = delete;
    FunctionOverride& operator=(const FunctionOverride&) = delete;

private:
    Function& m_target;   // The process-global entry point, used only on this test's thread.
    Function m_original;  // The driver function to restore before teardown.
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the driver calls the injected
// functions through plain function pointers, so their counters and the real entry point are here.

// Injection counters are accessed only by the test thread during synchronous Vulkan calls.
unsigned g_allocations = 0;
unsigned g_waits = 0;
unsigned g_layouts = 0;
unsigned g_fault_queries = 0;
// The driver's own vkAllocateDescriptorSets, which the injected one calls after its one failure.
PFN_vkAllocateDescriptorSets g_allocate = nullptr;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Stands in for vkGetDeviceFaultInfoEXT: checks the query it is given and reports one invalid read.
VKAPI_ATTR VkResult VKAPI_CALL
query_device_fault(VkDevice device, VkDeviceFaultCountsEXT* counts, VkDeviceFaultInfoEXT* info) {
    ++g_fault_queries;
    CHECK(device == detail::g->device);
    CHECK(counts->addressInfoCount > 0);
    CHECK(counts->vendorInfoCount > 0);
    CHECK(counts->vendorBinarySize == 0);
    CHECK(info->pVendorBinaryData == nullptr);
    constexpr char kDescription[] = "Injected GPU fault";

    std::ranges::copy(kDescription, info->description);
    info->pAddressInfos[0] = {VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_EXT, 0x1000, 16};
    counts->addressInfoCount = 1;
    counts->vendorInfoCount = 0;

    return VK_INCOMPLETE;
}

// Checks that a lost device queries its fault once when supported, and never when not.
void test_device_fault_query() {
    // NVIDIA only permits querying checkpoints on a lost device.
    std::unique_ptr<detail::GpuBreadcrumbs> checkpoints;

    // Set NVIDIA's checkpoints aside, since the device here is not lost.
    if (detail::g->gpu_breadcrumbs && detail::g->gpu_breadcrumbs->nvidia) {
        checkpoints = std::move(detail::g->gpu_breadcrumbs);
    }

    const FunctionOverride injected(vkGetDeviceFaultInfoEXT, query_device_fault);

    {
        const FunctionOverride unsupported(detail::g->device_fault_enabled, false);
        CHECK(!detail::check(VK_ERROR_DEVICE_LOST, "injected unsupported device loss"));
        CHECK(g_fault_queries == 0);
    }
    detail::g->device_fault_reported.clear();
    const FunctionOverride supported(detail::g->device_fault_enabled, true);

    CHECK(!detail::check(VK_ERROR_DEVICE_LOST, "injected device loss"));
    CHECK(!detail::check(VK_ERROR_DEVICE_LOST, "injected repeated device loss"));
    CHECK(g_fault_queries == 1);

    // Give back the checkpoints set aside above.
    if (checkpoints) {
        detail::g->gpu_breadcrumbs = std::move(checkpoints);
    }
}

// Fails once so a regression that retries incorrectly fails a count check instead of hanging CI.
VKAPI_ATTR VkResult VKAPI_CALL fail_descriptor_allocation(
    VkDevice device, const VkDescriptorSetAllocateInfo* info, VkDescriptorSet* sets
) {
    ++g_allocations;
    return g_allocations == 1 ? VK_ERROR_OUT_OF_DEVICE_MEMORY : g_allocate(device, info, sets);
}

// A rejected submit has no work or signalled fence for the host to wait on.
VKAPI_ATTR VkResult VKAPI_CALL fail_submit(VkQueue, std::uint32_t, const VkSubmitInfo*, VkFence) {
    return VK_ERROR_OUT_OF_HOST_MEMORY;
}

// A bad implementation must fail promptly rather than wait forever on the rejected submit.
VKAPI_ATTR VkResult VKAPI_CALL
count_waits(VkDevice, std::uint32_t, const VkFence*, VkBool32, std::uint64_t) {
    ++g_waits;
    return VK_TIMEOUT;
}

// Stops shader module creation before any dependent layout/pipeline can be created.
VKAPI_ATTR VkResult VKAPI_CALL fail_module(
    VkDevice, const VkShaderModuleCreateInfo*, const VkAllocationCallbacks*, VkShaderModule*
) {
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

// Descriptor layout failure must stop linking before the pipeline layout is attempted.
VKAPI_ATTR VkResult VKAPI_CALL fail_set_layout(
    VkDevice,
    const VkDescriptorSetLayoutCreateInfo*,
    const VkAllocationCallbacks*,
    VkDescriptorSetLayout*
) {
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

// Counts an illegal continuation without handing an invalid descriptor layout to the real driver.
VKAPI_ATTR VkResult VKAPI_CALL count_pipeline_layouts(
    VkDevice, const VkPipelineLayoutCreateInfo*, const VkAllocationCallbacks*, VkPipelineLayout*
) {
    ++g_layouts;
    return VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

// Uses one workgroup and no textures, so descriptor fault coverage needs no rendered scene.
bool build_compute(openrac::renderer::Shader& shader, std::string& error) {
    return shader.build_compute(
        "Vulkan failure fixture",
        "#version 430 core\nlayout(local_size_x=1) in; void main() {}",
        error
    );
}

// Invalid upload ranges and mip levels must not wrap arithmetic or discard the previous texture.
void test_rejects_invalid_resource_ranges() {
    constexpr std::array<std::uint8_t, 4> kBytes{1, 2, 3, 4};
    GLuint buffer = 0;

    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, kBytes.size(), kBytes.data(), GL_STATIC_DRAW);
    const auto maximum = std::numeric_limits<GLintptr>::max();

    glBufferSubData(GL_ARRAY_BUFFER, maximum, maximum, kBytes.data());
    CHECK(glGetError() == openrac::gl::kGlInvalidValue);
    CHECK(detail::g->buffers.find(buffer)->data.size() == kBytes.size());
    CHECK(std::equal(kBytes.begin(), kBytes.end(), detail::g->buffers.find(buffer)->data.begin()));
    glBufferSubData(GL_ARRAY_BUFFER, 0, kBytes.size(), nullptr);
    CHECK(glGetError() == openrac::gl::kGlInvalidValue);
    glDeleteBuffers(1, &buffer);

    GLuint texture = 0;

    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, kBytes.data());
    const auto image = detail::g->textures.find(texture)->image;

    glTexImage2D(
        GL_TEXTURE_2D,
        std::numeric_limits<unsigned>::digits,
        GL_RGBA8,
        1,
        1,
        0,
        GL_RGBA,
        GL_UNSIGNED_BYTE,
        nullptr
    );
    CHECK(glGetError() == openrac::gl::kGlInvalidValue);
    glTexImage2D(
        GL_TEXTURE_2D,
        0,
        GL_RGBA8,
        std::numeric_limits<int>::max(),
        1,
        0,
        GL_RGBA,
        GL_UNSIGNED_BYTE,
        nullptr
    );
    CHECK(glGetError() == openrac::gl::kGlInvalidValue);
    CHECK(detail::g->textures.find(texture)->image == image);
    glDeleteTextures(1, &texture);
}

// Shader module allocation errors surface through the normal build result and diagnostic log.
void test_shader_module_failure_is_reported() {
    openrac::renderer::Shader shader;
    std::string error;
    const FunctionOverride injected(vkCreateShaderModule, fail_module);

    CHECK(!build_compute(shader, error));
    CHECK(error.find("shader module") != std::string::npos);
    CHECK(error.find(std::to_string(VK_ERROR_OUT_OF_DEVICE_MEMORY)) != std::string::npos);
}

// Failed descriptor layouts neither leak null handles downstream nor lose their driver diagnostic.
void test_shader_layout_failure_stops_linking() {
    openrac::renderer::Shader shader;
    std::string error;

    g_layouts = 0;
    const FunctionOverride descriptor(vkCreateDescriptorSetLayout, fail_set_layout);
    const FunctionOverride pipeline(vkCreatePipelineLayout, count_pipeline_layouts);

    CHECK(!build_compute(shader, error));
    CHECK(error.find("descriptor set layout") != std::string::npos);
    CHECK(g_layouts == 0);
}

// A depth-only surviving allocation must not conceal an explicitly attached but missing colour
// image.
void test_framebuffer_rejects_unallocated_attachment() {
    std::array<GLuint, 2> textures{};

    glGenTextures(static_cast<GLsizei>(textures.size()), textures.data());
    glBindTexture(GL_TEXTURE_2D, textures[1]);
    glTexImage2D(
        GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, 1, 1, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr
    );
    GLuint framebuffer = 0;

    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[0], 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, textures[1], 0);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteTextures(static_cast<GLsizei>(textures.size()), textures.data());
}

// Impossible upload sizes fail before staging allocation or pointer arithmetic.
void test_upload_size_overflow_is_rejected() {
    bool rejected = false;

    // A ring of the largest size has to throw rather than wrap its arithmetic.
    try {
        (void)detail::ring(std::numeric_limits<VkDeviceSize>::max());
    } catch (const std::length_error&) {
        rejected = true;
    }

    CHECK(rejected);
}

// Loading/menu backgrounds copied into MSAA targets must populate every sample without Vulkan
// blits.
void test_single_sample_colour_expands_into_msaa() {
    // A device without multisampling has no single-to-multisample transition to exercise.
    if (openrac::renderer::FrameBuffer::max_samples() == 1) {
        return;
    }

    constexpr std::array<std::uint8_t, 16> kPattern{
        255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 0, 255
    };
    openrac::renderer::FrameBuffer source;
    openrac::renderer::FrameBuffer target;
    std::string error;

    CHECK(source.create(2, 2, error));
    // Some software drivers support 4x but not 2x; use an advertised count, not a downgraded 1x.
    CHECK(target.create(2, 2, error, openrac::renderer::FrameBuffer::max_samples()));
    CHECK(detail::target_of(target.id()).samples != VK_SAMPLE_COUNT_1_BIT);
    glBindTexture(GL_TEXTURE_2D, source.colour_texture());
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, kPattern.data());
    const auto expected = source.read_rgba();

    CHECK(expected.size() == kPattern.size());
    source.blit_to(target.id(), 2, 2);
    CHECK(target.read_rgba() == expected);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, source.id());
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.id());
    const auto state = detail::g->state;

    glBlitFramebuffer(0, 0, 2, 2, 2, 2, 0, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    CHECK(detail::g->state.program == state.program);
    CHECK(detail::g->state.unit_2d == state.unit_2d);
    CHECK(
        std::equal(std::begin(state.viewport), std::end(state.viewport), detail::g->state.viewport)
    );
    const auto flipped = target.read_rgba();

    CHECK(flipped.size() == expected.size());

    // Both axes reverse the four texels while preserving their RGBA channel order.
    for (std::size_t byte = 0; byte < flipped.size() && flipped.size() == expected.size(); ++byte) {
        const auto source_byte = (expected.size() / 4 - 1 - byte / 4) * 4 + byte % 4;

        CHECK(flipped[byte] == expected[source_byte]);
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

// Conflicting imports must be rejected before any layout change or callback records GPU work.
void test_native_compute_rejects_conflicting_images() {
    GLuint texture = 0;

    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    CHECK(vk::allocate_storage_texture(texture, openrac::renderer::gpu::Format::Rgba8, 1, 1));
    const auto image = detail::g->textures.find(texture)->image;
    const auto layout = image->layout;
    const std::array<vk::NativeImageUse, 2> uses{{{texture, false}, {texture, true}}};
    bool called = false;

    const auto record = [&called](VkCommandBuffer, std::span<const vk::NativeImage>) {
        called = true;
        return true;
    };
    CHECK(!vk::temporal_compute("native import test", uses, record));
    CHECK(!called);
    CHECK(image->layout == layout);
    render_opt::reset();
    glDeleteTextures(1, &texture);
}

// Enhanced passes cannot dispatch outside the workgroup counts reported by the device.
void test_rejects_oversized_dispatch() {
    const auto before = vk::submission_counters().commands;
    auto& maximum = detail::g->properties.limits.maxComputeWorkGroupCount[0];
    const auto original = maximum;

    // Some drivers allow UINT32_MAX groups; use a smaller cached limit to avoid a wrapping test
    // input.
    maximum = 1;
    openrac::gl::glDispatchCompute(2, 1, 1);
    maximum = original;
    CHECK(glGetError() == openrac::gl::kGlInvalidValue);
    CHECK(vk::submission_counters().commands == before);
}

// Descriptor OOM is fatal for this recording rather than an instruction to allocate more pools.
void test_descriptor_failure_is_not_retried() {
    openrac::renderer::Shader shader;
    std::string error;

    CHECK(build_compute(shader, error));
    shader.use();
    render_opt::set(render_opt::Opt::VkPersistentDescriptors, false);
    g_allocate = vkAllocateDescriptorSets;
    g_allocations = 0;
    const FunctionOverride injected(vkAllocateDescriptorSets, fail_descriptor_allocation);
    bool rejected = false;

    // The injected allocation failure has to end the dispatch with its own message.
    try {
        openrac::test::graph_dispatch(openrac::gl::glDispatchCompute, 1, 1, 1);
    } catch (const std::runtime_error& failure) {
        rejected =
            std::string(failure.what()).find("allocate frame descriptors") != std::string::npos;
    }

    CHECK(rejected);
    CHECK(g_allocations == 1);
    render_opt::reset();
}

// A failed queue submit leaves the slot unsubmitted and does not enter its fence wait.
void test_failed_submit_never_waits() {
    const openrac::crash::BreadcrumbScope trail(42);

    g_waits = 0;
    const FunctionOverride submit(vkQueueSubmit, fail_submit);
    const FunctionOverride wait(vkWaitForFences, count_waits);
    bool rejected = false;

    // The failed submit has to surface as a recording failure, not a wait.
    try {
        detail::flush_and_wait();
    } catch (const vk::RecordingFailure& failure) {
        rejected = std::string(failure.what()).find("submit frame") != std::string::npos;
    }

    CHECK(rejected);
    CHECK(g_waits == 0);
    CHECK(!detail::frame().submitted);
    openrac::crash::Breadcrumbs::Snapshot breadcrumbs;
    const auto count = openrac::crash::breadcrumbs().snapshot(breadcrumbs);

    CHECK(std::any_of(breadcrumbs.begin(), breadcrumbs.begin() + count, [](const auto& entry) {
        return entry.value == 42
               && std::string_view(entry.message).starts_with("Vulkan submit frame:");
    }));
    CHECK(std::any_of(breadcrumbs.begin(), breadcrumbs.begin() + count, [](const auto& entry) {
        return entry.value == 42 && std::string_view(entry.message) == "failed graph queue submit";
    }));
}

// Unsupported external layouts return an import error without throwing across the graph interface.
void test_graph_rejects_unknown_layout() {
    openrac::renderer::FrameBuffer target;
    std::string error;

    CHECK(target.create(1, 1, error));
    auto* texture = detail::g->textures.find(target.colour_texture());

    CHECK(texture && texture->image);
    // The invalid layout exists only while no driver command can consume this borrowed image.
    {
        const FunctionOverride layout(texture->image->layout, static_cast<VkImageLayout>(-1));
        vk::GraphExecution execution;
        const auto imported = execution.import_image("unknown layout", target.colour_texture());
        CHECK(!imported);
        CHECK(imported.error().message.find("unsupported graph import") != std::string::npos);
    }
    target.release();
}

// A callback failure cannot release an image already named by the recording's graph barriers.
void test_failed_graph_retains_images() {
    namespace graph = openrac::renderer::graph;
    openrac::renderer::FrameBuffer target;
    std::string error;

    CHECK(target.create(1, 1, error));
    const auto image = detail::g->textures.find(target.colour_texture())->image;
    vk::GraphExecution execution;

    const auto output = execution.import_image(
        "failed output", target.colour_texture(), vk::InitialContents::Discard
    );
    CHECK(output);
    execution.add_pass(
        {"fail after barrier",
         {{*output,
           {},
           {graph::Stage::ComputeShader, graph::Access::Write, graph::Layout::General}}}}
    );
    // No draw binds the image; the executor itself must retain the barrier's allocation lifetime.
    const auto failed =
        execution.run([](unsigned) { throw std::runtime_error("injected callback failure"); });
    CHECK(!failed);
    CHECK(image->touched == detail::g->recording);
    target.release();
}

// Checks that each pass of a graph leaves a begin and an end breadcrumb with its name.
void test_gpu_breadcrumbs() {
    auto* state = detail::g->gpu_breadcrumbs.get();

    // Breadcrumbs exist only where the device supports them; there is nothing to check without.
    if (!state) {
        return;
    }

    vk::GraphExecution execution;

    execution.add_pass({"breadcrumb test pass", {}});
    const auto before = state->next;

    CHECK(execution.run([](unsigned) {}));
    CHECK(state->next == before + 2);
    detail::flush_and_wait();

    // The two breadcrumbs the pass wrote: its begin, then its end.
    for (std::uint32_t id = before + 1; id <= before + 2; ++id) {
        const auto slot = id % state->markers.size();
        const auto& marker = state->markers[slot];

        CHECK(marker.id == id);
        CHECK(std::string_view(marker.pass.data()) == "breadcrumb test pass");
        CHECK(marker.end == (id == before + 2));

        // A mapped buffer holds the id the GPU wrote, where the device gives one.
        CHECK(!state->mapped || state->mapped[slot] == id);
    }
}

// The side of the frame the memory tests draw, in pixels: over kLargestImage, its halves under it.
constexpr int kFrameSide = 16;
// The largest image side the device is made to allow, so that a copy of the frame has no storage.
constexpr std::uint32_t kLargestImage = 15;

// A glow whose copy of the frame has no memory leaves the frame as it was, and a later one glows.
void test_glow_without_memory_leaves_the_frame() {
    using namespace openrac::renderer;
    FrameBuffer frame;
    std::string error;

    CHECK(frame.create(kFrameSide, kFrameSide, error));

    const RenderTarget target{frame.id(), kFrameSide, kFrameSide};

    // Half red, opaque.
    gpu::clear(target, {0.5f, 0.0f, 0.0f, 1.0f});

    const auto before = frame.read_rgba();
    ScreenEffects effects;
    ScreenEffect effect;
    const auto start = gpu::AllocationRetry::Clock::now();

    effect.kind = ScreenEffectKind::Glow;
    effect.tint = 0x80808080u;  // 0x80 is 1.0.
    effect.strength = 0x80;

    {
        const FunctionOverride injected(
            detail::g->properties.limits.maxImageDimension2D, kLargestImage
        );

        effects.apply(effect, target, frame.id(), start);
    }

    CHECK(frame.read_rgba() == before);
    effects.apply(effect, target, frame.id(), start + gpu::AllocationRetry::kDelay);
    // The whole frame passes the threshold, so its red is added to itself.
    CHECK(frame.read_rgba()[0] > before[0]);
    effects.release();
    frame.release();
}

// Draws `recording`, with or without memory for copies of the frame, and returns the first pixel's
// red, green and blue.
std::array<std::uint8_t, 3> draw_recording(
    const openrac::renderer::FrameRecording& recording, bool memory
) {
    using namespace openrac::renderer;
    Renderer renderer;
    FrameBuffer frame;
    std::string error;

    CHECK(renderer.add(std::make_unique<DirectRenderer>("hud", Bucket::Hud), error) != nullptr);
    CHECK(renderer.init(error));
    CHECK(frame.create(kFrameSide, kFrameSide, error));

    std::vector<FrameSplice> splices;

    // Every command, in order.
    for (std::uint32_t i = 0; i < recording.commands.size(); ++i) {
        splices.push_back({0, i});
    }

    FrameInput input;

    input.recording = &recording;
    input.splices = splices;

    {
        auto& largest = detail::g->properties.limits.maxImageDimension2D;
        const FunctionOverride injected(largest, memory ? largest : kLargestImage);

        renderer.render(input, {frame.id(), kFrameSide, kFrameSide});
    }

    const auto pixels = frame.read_rgba();

    frame.release();
    renderer.release();

    return {pixels[0], pixels[1], pixels[2]};
}

// The draw of a kept picture of the frame is left out when there was no memory to keep it.
void test_picture_without_memory_is_not_drawn() {
    using namespace openrac::renderer;
    constexpr std::uint32_t kPicture = 5;          // Any picture id of a game's.
    constexpr std::uint32_t kGreen = 0x8000FF00u;  // 0xAABBGGRR
    constexpr std::uint32_t kBlue = 0x80FF0000u;   // 0xAABBGGRR
    FrameRecording recording;

    recording.commands =
        {{.op = FrameOp::Fill, .rgba = kGreen},
         {.op = FrameOp::Snapshot, .index = kPicture},
         {.op = FrameOp::Fill, .rgba = kBlue},
         {.op = FrameOp::Picture, .index = kPicture}};
    CHECK((draw_recording(recording, true) == std::array<std::uint8_t, 3>{0, 0xFF, 0}));
    CHECK((draw_recording(recording, false) == std::array<std::uint8_t, 3>{0, 0, 0xFF}));
}

// Runs every check in one tiny context; injected entry points are restored before shutdown.
int run_tests() {
    vk::Config config;

    config.width = 8;  // A tiny attachment suffices; these tests do not rasterise scenes.
    config.height = 8;
    config.validation = true;
    config.compile_missing_shaders = true;  // Failure injection uses custom GLSL fixtures.
    std::string error;

    // Hosts without Vulkan report a CTest skip rather than passing without exercising the backend.
    if (!vk::open(config, error)) {
        std::printf("SKIP: Vulkan unavailable: %s\n", error.c_str());
        return 77;
    }

    test_rejects_invalid_resource_ranges();
    test_shader_module_failure_is_reported();
    test_shader_layout_failure_stops_linking();
    test_framebuffer_rejects_unallocated_attachment();
    test_upload_size_overflow_is_rejected();
    test_single_sample_colour_expands_into_msaa();
    test_glow_without_memory_leaves_the_frame();
    test_picture_without_memory_is_not_drawn();
    test_native_compute_rejects_conflicting_images();
    test_graph_rejects_unknown_layout();
    test_failed_graph_retains_images();
    test_gpu_breadcrumbs();
    test_rejects_oversized_dispatch();
    test_descriptor_failure_is_not_retried();
    test_failed_submit_never_waits();
    test_device_fault_query();
    CHECK(vk::submission_counters().validation_errors == 0);
    vk::close();

    return openrac::test::result();
}

}  // namespace

int main() {
    // An exception from the context fails the test with its message instead of aborting the run.
    try {
        return run_tests();
    } catch (const std::exception& failure) {
        std::fprintf(stderr, "Vulkan failure regression: %s\n", failure.what());
    } catch (...) {
        std::fprintf(stderr, "Vulkan failure regression: unexpected exception\n");
    }

    return 1;
}
