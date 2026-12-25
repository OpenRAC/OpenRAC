// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The pipeline of a draw (vk_internal.h): vertex formats and fixed-function state as a key, the
// Vulkan pipeline made once for each key and kept in the pipeline cache, whole or linked from
// parts, and the warm-up after which a pipeline made counts as a hitch (vk.h,
// begin_pipeline_warmup).

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <format>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>
#include <volk.h>

#include "common/profiler.h"
#include "polaris/backends/vulkan/commands/render_passes.h"
#include "polaris/backends/vulkan/pipelines/vk_pipelines_internal.h"
#include "polaris/backends/vulkan/vk_internal.h"
#include "polaris/core/settings/render_opt.h"

namespace openrac::vk::detail {

namespace {

// ---- Pipelines ----

// Keeps the complete graphics key after either cache or pre-warm lookup.
VkPipeline remember_pipeline(Program& program, std::string_view key, VkPipeline pipeline) {
    program.last_pipeline_key.assign(key);
    program.last_pipeline = pipeline;

    const auto linked = g->libraries.linked.find(pipeline);

    program.last_live_modes = linked != g->libraries.linked.end() && linked->second;

    return pipeline;
}

// Puts the modes of `p`'s draw where a pipeline linked for any modes reads them.
void write_live_modes(Program& p) {
    // Only such a pipeline reads them there.
    if (!p.last_live_modes) {
        return;
    }

    // Each mode the default block has a place for; an unchanged one uploads nothing.
    for (const Program::Mode& mode : p.modes) {
        // The mode's value goes from the CPU's copy to the block.
        if (mode.live >= 0
            && std::memcmp(
                   p.uniforms.data() + mode.live,
                   p.uniforms.data() + mode.offset,
                   sizeof(std::int32_t)
               ) != 0) {
            std::memcpy(
                p.uniforms.data() + mode.live, p.uniforms.data() + mode.offset, sizeof(std::int32_t)
            );
            p.uniforms_dirty = true;
        }
    }
}

}  // namespace

// ---- Pipelines ----

int input_kind(glsl::Type type) {
    // Every other type is made of floats.
    switch (type) {
        case glsl::kUint:
        case glsl::kUvec2:
        case glsl::kUvec3:
        case glsl::kUvec4:
            return 1;
        case glsl::kInt:
        case glsl::kIvec2:
        case glsl::kIvec3:
        case glsl::kIvec4:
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
// (State::clip_zero_to_one), the material texture capacity, and every feature mode, fixed by
// this variant for both stages.
struct PipelineConstants {
    VkBool32 zero_to_one;               // kClipZeroToOneConstant.
    VkBool32 live_modes;                // kLiveModesConstant.
    std::uint32_t material_textures;    // kMaterialTextureCapacityConstant.
    std::int32_t mode[kModeConstants];  // kModeConstantBase + n.
};

// The constants of a pipeline and where the stages find them. Filled in place: the infos point
// into it.
struct PipelineSpecialisation {
    PipelineConstants values{};                              // The constants' values.
    VkSpecializationMapEntry entries[3 + kModeConstants]{};  // Where each constant is.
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
    c.values.live_modes = k.mode_count == kLiveModes ? VK_TRUE : VK_FALSE;
    c.entries[1] = {kLiveModesConstant, offsetof(PipelineConstants, live_modes), sizeof(VkBool32)};
    c.count = 2;
    const std::uint32_t modes =
        k.mode_count == kLiveModes ? 0 : std::min<std::uint32_t>(k.mode_count, kModeConstants);

    // Each mode of the key becomes one specialisation constant.
    for (std::uint32_t n = 0; n < modes; ++n) {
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
    };  // The topology.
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

    // The attachments' formats, or a render pass object of them.
    if (g->dynamic_rendering) {
        info.pNext = &rendering;
    } else {
        info.renderPass = compatible_render_pass(
            colour_format, rendering.depthAttachmentFormat, state.multisample.rasterizationSamples
        );
    }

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
            l.inputs = k.inputs;
            std::memcpy(l.input, k.input, sizeof l.input);
            break;
        case LibraryPart::PreRaster:
            l.program = k.program;
            l.polygon = k.polygon;
            // The rasteriser's depth clamp and the vertex stage's specialisation constant
            // (State::clip_zero_to_one) are this part's: left out, a part made for -w to w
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

// Returns the key the parts of the pipeline of key `k` for program `p` are made for: one of any
// modes, made ahead with the program. The clamped fragment stage has none made ahead, so its
// parts take the exact modes.
PipelineKey parts_key(const Program& p, const PipelineKey& k) {
    PipelineKey key = k;

    // Any modes: the parts read them from the uniforms.
    if (!p.modes.empty() && k.clamp_colour == 0) {
        key.mode_count = kLiveModes;
        std::ranges::fill(key.mode, 0);
    }

    return key;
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

// Notes that the seed's key at `place` of the manifest is this machine's own from now on.
void adopt_seed_key(std::size_t place) {
    PipelineManifest& manifest = g->manifest;
    ManifestKey& entry = manifest.keys[place];

    entry.age = 0;
    entry.source = ManifestSource::Run;
    ++manifest.added;
}

// Notes that a draw uses `pipeline`: one made from the seed becomes this machine's own key.
// Hot path: called when a draw changes its pipeline; empty but on a run that makes the seed.
void note_seed_drawn(VkPipeline pipeline) {
    PipelineManifest& manifest = g->manifest;

    // Nothing of the seed is waiting for its first draw.
    if (manifest.undrawn.empty()) {
        return;
    }

    // The seed's, at its first draw.
    if (const auto found = manifest.undrawn.find(pipeline); found != manifest.undrawn.end()) {
        adopt_seed_key(found->second.place);
        manifest.undrawn.erase(found);
    }
}

// Notes that a worker made `pipeline` from the seed's key at `place` of the manifest.
void note_seed_made(std::size_t place, VkPipeline pipeline) {
    PipelineManifest& manifest = g->manifest;
    ManifestKey& entry = manifest.keys[place];

    // A draw made it its own while the worker was at it.
    if (entry.source == ManifestSource::Run) {
        return;
    }

    entry.source = ManifestSource::SeedMade;
    ++manifest.added;
    manifest.undrawn.insert_or_assign(
        pipeline, PipelineManifest::Undrawn{place, g->submission.frames_presented}
    );
}

}  // namespace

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

        // The seed's: the next runs make it ahead only if this one draws with it.
        if (done.seed.has_value()) {
            note_seed_made(*done.seed, done.pipeline);
        }
    }

    w.ready.clear();
}

namespace {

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

// Takes the exact warmed pipeline. One still queued or being built is waited for, unless pipelines
// are linked from parts: the draw links one now, and the exact one is made next.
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
            note_seed_drawn(*made);
            return *made;
        }

        const bool queued = move_to_front(w.queue, k, PrewarmPart::Whole);

        // Not the pre-warm's, or not worth the wait: the draw makes it.
        if (libraries_enabled() || (!queued && !is_making(w, k, PrewarmPart::Whole))) {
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

// Queues the whole pipeline of key `k` for a worker once, unless it is being made or queued
// already: before the level loads, or at any time when the linked one reads its modes from the
// uniforms (`live_modes`), which costs the GPU more.
void queue_whole_pipeline(
    const Program& p, const PipelineKey& k, VkShaderModule fragment, bool live_modes
) {
    PipelinePrewarm& w = g->prewarm;
    const std::lock_guard lock(w.mutex);

    // Once.
    if ((live_modes || !w.level_loaded) && !is_making(w, k, PrewarmPart::Whole)
        && std::ranges::none_of(w.queue, [&k](const PrewarmJob& job) {
               return job.part == PrewarmPart::Whole && same_key(job.key, k);
           })) {
        w.queue.push_front({k, p.vertex, fragment, p.layout, PrewarmPart::Whole});
        start_workers(w);
        w.changed.notify_all();
    }
}

// Links the pipeline of key `k` for program `p` from its four parts, without the driver's
// link-time optimisation, which is what makes it fast (VK_EXT_graphics_pipeline_library's fast
// linking); the whole pipeline is queued for a worker, which replaces it. Null when a part or the
// link is refused, and the draw makes the whole one itself.
VkPipeline link_pipeline(Program& p, const PipelineKey& k, VkShaderModule fragment) {
    const profiling::Zone trace("Vulkan pipeline link");
    std::array<VkPipeline, 4> parts{};
    const PipelineKey from = parts_key(p, k);
    const bool live_modes = from.mode_count == kLiveModes;

    // Each part, made before or now; one refused ends the link.
    for (const LibraryPart part :
         {LibraryPart::VertexInput,
          LibraryPart::PreRaster,
          LibraryPart::Fragment,
          LibraryPart::Output}) {
        const VkPipeline made = library_for(p, from, part, fragment);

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

    g->libraries.linked.insert_or_assign(pipeline, live_modes);
    ++g->libraries.links;
    ++g->submission.pipelines_linked;

    // Upgrade the linked pipeline while loading, and one of any modes always. Otherwise the linked
    // pipeline draws as fast during gameplay, and the manifest can warm the whole one next time.
    if (prewarm_enabled()) {
        queue_whole_pipeline(p, k, fragment, live_modes);
    }

    return pipeline;
}

}  // namespace

void record_manifest_key(const Program& p, const PipelineKey& k) {
    // A program linked before the manifest knew it; or a key of the clamped stage (an HDR frame's),
    // which the pre-warm worker cannot make.
    if (p.identity == 0 || k.clamp_colour != 0) {
        return;
    }

    PipelineManifest& manifest = g->manifest;
    ManifestKey entry{k, 0};

    entry.key.program = p.identity;
    std::string bytes = key_bytes(entry.key);

    // Known: made again this run.
    if (const auto found = manifest.index.find(bytes); found != manifest.index.end()) {
        ManifestKey& known = manifest.keys[found->second];

        known.age = 0;

        // The seed's, first drawn with now.
        if (known.source != ManifestSource::Run) {
            adopt_seed_key(found->second);
        }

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

namespace {

// A pre-warm worker: makes each queued job's pipeline or part, in order, until stop is set, or as a
// `helper` until the whole game's are made. Runs on its own thread (PipelinePrewarm::workers) and touches nothing but `w` and the device.
void run_prewarm_worker(PipelinePrewarm& w, bool helper) {
    profiling::thread_name("Pipeline warmup");
    std::unique_lock lock(w.mutex);

    // Ends when stop_pipeline_prewarm sets stop.
    for (;;) {
        const auto done = [&w, helper] {
            return w.stop || (helper && !w.whole_game);
        };

        w.changed.wait(lock, [&w, &done] { return done() || !w.queue.empty(); });

        // Closing, or a helper no longer needed: what is still queued is left.
        if (done()) {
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

        w.ready.push_back({job.key, job.part, pipeline, job.seed});
        ++w.made;
        const auto mine = std::ranges::find_if(w.making, [&job](const auto& made) {
            return made.second == job.part && same_key(made.first, job.key);
        });
        w.making.erase(mine);
        w.changed.notify_all();
    }
}

// Starts `count` workers of `w`.
void add_workers(PipelinePrewarm& w, unsigned count, bool helpers) {
    // Each worker's body, on its own thread until stop_pipeline_prewarm at the latest.
    for (unsigned n = 0; n < count; ++n) {
        w.workers.emplace_back([&w, helpers] { run_prewarm_worker(w, helpers); });
    }
}

// Returns how many workers start with the first job.
unsigned worker_count() {
#if defined(__ANDROID__)
    // Concurrent mobile driver compilations can exceed the app's memory budget.
    return 1;
#else
    return std::clamp(std::thread::hardware_concurrency() / 2, 1U, 8U);
#endif
}

}  // namespace

void start_workers(PipelinePrewarm& w) {
    // Running until the backend closes.
    if (w.started) {
        return;
    }

    add_workers(w, worker_count(), false);
    w.started = true;
}

void add_helpers(PipelinePrewarm& w) {
    // Added with the first of the whole game's programs.
    if (std::exchange(w.whole_game, true)) {
        return;
    }

#if !defined(__ANDROID__)
    constexpr unsigned kMost = 16;
    constexpr unsigned kLeftFree = 2;
    const unsigned threads = std::thread::hardware_concurrency();
    const unsigned wanted = std::min(threads - std::min(threads, kLeftFree), kMost);

    add_workers(w, wanted - std::min(wanted, worker_count()), true);
#endif
}

bool fixed_state_dynamic() {
    // Linked pipelines take it as dynamic state too, so that a program's shader parts are few.
    return g->extended_dynamic_state
           && (renderer::render_opt::enabled(renderer::render_opt::Opt::VkExtendedDynamicState)
               || libraries_enabled());
}

FixedState fixed_state(const Target& t) {
    const State& s = g->state;
    FixedState f{};

    f.cull = s.cull ? s.cull_face : VK_CULL_MODE_NONE;
    f.front = s.front_face;

    // No depth attachment: no depth or stencil test.
    if (t.depth == nullptr) {
        return f;
    }

    // Depth is written only while it is tested.
    f.depth_test = s.depth_test ? 1 : 0;
    f.depth_write = s.depth_test && s.depth_mask ? 1 : 0;
    f.depth_func = s.depth_test ? s.depth_func : 0;

    // The stencil test, where the target has stencil.
    if (s.stencil_test && has_stencil(t.depth->format)) {
        f.stencil = 1;
        f.stencil_func = s.stencil_func;
        f.front_ops[0] = s.stencil_front.sfail;
        f.front_ops[1] = s.stencil_front.dppass;
        f.front_ops[2] = s.stencil_front.dpfail;
        f.back_ops[0] = s.stencil_back.sfail;
        f.back_ops[1] = s.stencil_back.dppass;
        f.back_ops[2] = s.stencil_back.dpfail;
    }

    return f;
}

namespace {

// Gives every marked feature its exact value, including modes with more than four observed values.
// Hot path: writes invalidate the cached values, so repeated draws share the same key data.
void key_modes(Program& p, PipelineKey& k) {
    // Integer writes invalidate this snapshot.
    if (p.key_modes_stale) {
        p.key_modes_stale = false;
        p.key_modes.fill(0);
        p.key_mode_count = static_cast<std::uint32_t>(p.modes.size());

        // CPU-only mode slots hold zero or the latest value written.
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
        k.src_rgb = s.blend_src_rgb;
        k.dst_rgb = s.blend_dst_rgb;
        k.src_a = s.blend_src_a;
        k.dst_a = s.blend_dst_a;
        k.equation = s.blend_equation;
    }

    k.colour_mask = (s.colour_mask[0] ? 1u : 0u) | (s.colour_mask[1] ? 2u : 0u)
                    | (s.colour_mask[2] ? 4u : 0u) | (s.colour_mask[3] ? 8u : 0u);
    k.colour_format = colour.format;
    k.clamp_colour = colour.clamp_writes ? 1 : 0;
}

}  // namespace

VkPipeline pipeline_for(
    Program& p, VkPrimitiveTopology mode, const Target& t, const Input* inputs, std::uint32_t count
) {
    const profiling::Zone trace("Vulkan pipeline");

    const State& s = g->state;
    PipelineKey k;

    std::memset(&k, 0, sizeof k);
    k.program = p.serial;
    k.topology = mode;
    k.polygon = s.wireframe && g->features.fillModeNonSolid ? 1 : 0;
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
        write_live_modes(p);
        return p.last_pipeline;
    }

    const std::uint64_t hash = hash_key(k);

    // A key made before.
    if (const VkPipeline made = find_pipeline(k, hash); made != VK_NULL_HANDLE) {
        note_seed_drawn(made);
        remember_pipeline(p, bytes, made);
        write_live_modes(p);
        return made;
    }

    // The first unseen variant is linked or compiled here; the manifest prewarms it on later runs.
    if (k.mode_count != 0) {
        ++g->submission.mode_pipelines;
    }

    const VkPipeline pipeline = remember_pipeline(p, bytes, make_pipeline(p, k, hash));

    write_live_modes(p);

    return pipeline;
}

}  // namespace openrac::vk::detail
