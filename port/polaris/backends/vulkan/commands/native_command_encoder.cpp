// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The native Vulkan command recording implementation used by graph executors.
#include "polaris/backends/vulkan/commands/native_command_encoder.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

#include "common/log.h"
#include "polaris/core/graph/recording_scope.h"

namespace openrac::vk {
namespace {
// The image commands this thread has recorded, counted by note_image_work. Only its own thread
// reads or writes it.
std::uint64_t& image_work() {
    thread_local std::uint64_t count = 0;

    return count;
}

// A tape's handle is its address with the low bit set. Real command buffers are pointers to
// driver objects, aligned, so their low bit is never set.
constexpr std::uintptr_t kTapeBit = 1;

// A copy of `count` items at `items` (none for a null pointer), for a command a tape keeps.
template <class Item>
std::vector<Item> copy_of(const Item* items, std::uint32_t count) {
    return items != nullptr ? std::vector<Item>(items, items + count) : std::vector<Item>{};
}

// Runs `command` on `buffer` now, or keeps it on the tape `buffer` stands in for.
template <class Command>
void run_or_keep(VkCommandBuffer buffer, Command command) {
    // A tape stands in for a pass that has not begun yet, so the command waits on it.
    if (CommandTape::of(buffer) != nullptr) {
        CommandTape::of(buffer)->keep(std::move(command));
        return;
    }

    command(buffer);
}

// True for a real command buffer. A tape keeps only commands a pass may hold; anything else is a
// caller's mistake, logged and not recorded.
bool real_buffer(VkCommandBuffer buffer, const char* command) {
    // A real buffer records the command; a tape cannot hold it.
    if (CommandTape::of(buffer) == nullptr) {
        return true;
    }

    log::error("vulkan: {} cannot be kept for a pass's end; it is left out", command);

    return false;
}
}  // namespace

VkCommandBuffer CommandTape::handle() {
    // NOLINTNEXTLINE(performance-no-int-to-ptr): a stand-in handle, never passed to Vulkan.
    return reinterpret_cast<VkCommandBuffer>(reinterpret_cast<std::uintptr_t>(this) | kTapeBit);
}

CommandTape* CommandTape::of(VkCommandBuffer buffer) {
    const auto bits = reinterpret_cast<std::uintptr_t>(buffer);

    // A real command buffer.
    if ((bits & kTapeBit) == 0) {
        return nullptr;
    }

    // NOLINTNEXTLINE(performance-no-int-to-ptr): the tape's own address, set by handle().
    return reinterpret_cast<CommandTape*>(bits & ~kTapeBit);
}

void CommandTape::keep(std::function<void(VkCommandBuffer)> command) {
    m_commands.push_back(std::move(command));
}

void CommandTape::replay(VkCommandBuffer buffer) {
    // The kept commands run in the order they were kept, then the tape is emptied for reuse.
    for (const auto& command : m_commands) {
        command(buffer);
    }

    clear();
}

void CommandTape::clear() {
    m_commands.clear();
}

void NativeCommandEncoder::note_image_work() {
    renderer::graph::require_recording();
    ++image_work();
}

std::uint64_t NativeCommandEncoder::image_work_count() {
    return image_work();
}

void NativeCommandEncoder::build_acceleration_structures(
    std::uint32_t count,
    const VkAccelerationStructureBuildGeometryInfoKHR* infos,
    const VkAccelerationStructureBuildRangeInfoKHR* const* ranges
) {
    renderer::graph::require_recording();

    // Never inside a pass.
    if (!real_buffer(m_buffer, "an acceleration structure build")) {
        return;
    }

    vkCmdBuildAccelerationStructuresKHR(m_buffer, count, infos, ranges);
}

void NativeCommandEncoder::begin_debug_utils_label(const VkDebugUtilsLabelEXT* p_label_info) {
    // A tape keeps the label's name and colour.
    if (CommandTape* tape = CommandTape::of(m_buffer); tape != nullptr) {
        VkDebugUtilsLabelEXT label = *p_label_info;

        label.pNext = nullptr;
        // Run by CommandTape::replay at the pass's end, on the recording thread.
        tape->keep([label, name = std::string(p_label_info->pLabelName)](VkCommandBuffer cmd) {
            VkDebugUtilsLabelEXT kept = label;
            kept.pLabelName = name.c_str();
            vkCmdBeginDebugUtilsLabelEXT(cmd, &kept);
        });
        return;
    }

    vkCmdBeginDebugUtilsLabelEXT(m_buffer, p_label_info);
}

void NativeCommandEncoder::begin_query(VkQueryPool query_pool, std::uint32_t query) {
    vkCmdBeginQuery(m_buffer, query_pool, query, 0);
}

bool NativeCommandEncoder::supports_begin_debug_utils_label() {
    return vkCmdBeginDebugUtilsLabelEXT != nullptr;
}

void NativeCommandEncoder::begin_rendering(const VkRenderingInfo* p_rendering_info) {
    // A pass begins in a real buffer.
    if (!real_buffer(m_buffer, "a pass's begin")) {
        return;
    }

    vkCmdBeginRendering(m_buffer, p_rendering_info);
}

// NOLINTNEXTLINE(readability-function-size): Mirrors the native Vulkan command signature.
void NativeCommandEncoder::bind_descriptor_sets(
    VkPipelineBindPoint pipeline_bind_point,
    VkPipelineLayout layout,
    std::uint32_t first_set,
    std::uint32_t descriptor_set_count,
    const VkDescriptorSet* p_descriptor_sets,
    std::uint32_t dynamic_offset_count,
    const std::uint32_t* p_dynamic_offsets
) {
    // A tape keeps copies of the sets and offsets.
    if (CommandTape* tape = CommandTape::of(m_buffer); tape != nullptr) {
        // Run by CommandTape::replay at the pass's end, on the recording thread.
        tape->keep([pipeline_bind_point,
                    layout,
                    first_set,
                    sets = copy_of(p_descriptor_sets, descriptor_set_count),
                    offsets =
                        copy_of(p_dynamic_offsets, dynamic_offset_count)](VkCommandBuffer cmd) {
            vkCmdBindDescriptorSets(
                cmd,
                pipeline_bind_point,
                layout,
                first_set,
                static_cast<std::uint32_t>(sets.size()),
                sets.data(),
                static_cast<std::uint32_t>(offsets.size()),
                offsets.data()
            );
        });
        return;
    }

    vkCmdBindDescriptorSets(
        m_buffer,
        pipeline_bind_point,
        layout,
        first_set,
        descriptor_set_count,
        p_descriptor_sets,
        dynamic_offset_count,
        p_dynamic_offsets
    );
}

void NativeCommandEncoder::bind_index_buffer(
    VkBuffer buffer, VkDeviceSize offset, VkIndexType index_type
) {
    // Run now, or by CommandTape::replay at the pass's end, on the recording thread.
    run_or_keep(m_buffer, [buffer, offset, index_type](VkCommandBuffer cmd) {
        vkCmdBindIndexBuffer(cmd, buffer, offset, index_type);
    });
}

void NativeCommandEncoder::bind_pipeline(
    VkPipelineBindPoint pipeline_bind_point, VkPipeline pipeline
) {
    // Run now, or by CommandTape::replay at the pass's end, on the recording thread.
    run_or_keep(m_buffer, [pipeline_bind_point, pipeline](VkCommandBuffer cmd) {
        vkCmdBindPipeline(cmd, pipeline_bind_point, pipeline);
    });
}

void NativeCommandEncoder::bind_vertex_buffers(
    std::uint32_t first_binding,
    std::uint32_t binding_count,
    const VkBuffer* p_buffers,
    const VkDeviceSize* p_offsets
) {
    // A tape keeps copies of the buffers and offsets.
    if (CommandTape* tape = CommandTape::of(m_buffer); tape != nullptr) {
        // Run by CommandTape::replay at the pass's end, on the recording thread.
        tape->keep([first_binding,
                    buffers = copy_of(p_buffers, binding_count),
                    offsets = copy_of(p_offsets, binding_count)](VkCommandBuffer cmd) {
            vkCmdBindVertexBuffers(
                cmd,
                first_binding,
                static_cast<std::uint32_t>(buffers.size()),
                buffers.data(),
                offsets.data()
            );
        });
        return;
    }

    vkCmdBindVertexBuffers(m_buffer, first_binding, binding_count, p_buffers, p_offsets);
}

// NOLINTNEXTLINE(readability-function-size): Mirrors the native Vulkan command signature.
void NativeCommandEncoder::blit_image(
    VkImage src_image,
    VkImageLayout src_image_layout,
    VkImage dst_image,
    VkImageLayout dst_image_layout,
    std::uint32_t region_count,
    const VkImageBlit* p_regions,
    VkFilter filter
) {
    note_image_work();

    // Never inside a pass.
    if (!real_buffer(m_buffer, "a blit")) {
        return;
    }

    vkCmdBlitImage(
        m_buffer,
        src_image,
        src_image_layout,
        dst_image,
        dst_image_layout,
        region_count,
        p_regions,
        filter
    );
}

void NativeCommandEncoder::clear_attachments(
    std::uint32_t attachment_count,
    const VkClearAttachment* p_attachments,
    std::uint32_t rect_count,
    const VkClearRect* p_rects
) {
    note_image_work();

    // A tape keeps copies of the attachments and rectangles.
    if (CommandTape* tape = CommandTape::of(m_buffer); tape != nullptr) {
        // Run by CommandTape::replay at the pass's end, on the recording thread.
        tape->keep([attachments = copy_of(p_attachments, attachment_count),
                    rects = copy_of(p_rects, rect_count)](VkCommandBuffer cmd) {
            vkCmdClearAttachments(
                cmd,
                static_cast<std::uint32_t>(attachments.size()),
                attachments.data(),
                static_cast<std::uint32_t>(rects.size()),
                rects.data()
            );
        });
        return;
    }

    vkCmdClearAttachments(m_buffer, attachment_count, p_attachments, rect_count, p_rects);
}

void NativeCommandEncoder::clear_color_image(
    VkImage image,
    VkImageLayout image_layout,
    const VkClearColorValue* p_color,
    std::uint32_t range_count,
    const VkImageSubresourceRange* p_ranges
) {
    note_image_work();

    // Never inside a pass.
    if (!real_buffer(m_buffer, "a colour image clear")) {
        return;
    }

    vkCmdClearColorImage(m_buffer, image, image_layout, p_color, range_count, p_ranges);
}

void NativeCommandEncoder::clear_depth_stencil_image(
    VkImage image,
    VkImageLayout image_layout,
    const VkClearDepthStencilValue* p_depth_stencil,
    std::uint32_t range_count,
    const VkImageSubresourceRange* p_ranges
) {
    note_image_work();

    // Never inside a pass.
    if (!real_buffer(m_buffer, "a depth image clear")) {
        return;
    }

    vkCmdClearDepthStencilImage(
        m_buffer, image, image_layout, p_depth_stencil, range_count, p_ranges
    );
}

void NativeCommandEncoder::copy_buffer(
    VkBuffer src_buffer,
    VkBuffer dst_buffer,
    std::uint32_t region_count,
    const VkBufferCopy* p_regions
) {
    renderer::graph::require_recording();

    // Never inside a pass.
    if (!real_buffer(m_buffer, "a buffer copy")) {
        return;
    }

    vkCmdCopyBuffer(m_buffer, src_buffer, dst_buffer, region_count, p_regions);
}

void NativeCommandEncoder::copy_buffer_to_image(
    VkBuffer src_buffer,
    VkImage dst_image,
    VkImageLayout dst_image_layout,
    std::uint32_t region_count,
    const VkBufferImageCopy* p_regions
) {
    note_image_work();

    // Never inside a pass.
    if (!real_buffer(m_buffer, "a buffer to image copy")) {
        return;
    }

    vkCmdCopyBufferToImage(
        m_buffer, src_buffer, dst_image, dst_image_layout, region_count, p_regions
    );
}

// NOLINTNEXTLINE(readability-function-size): Mirrors the native Vulkan command signature.
void NativeCommandEncoder::copy_image(
    VkImage src_image,
    VkImageLayout src_image_layout,
    VkImage dst_image,
    VkImageLayout dst_image_layout,
    std::uint32_t region_count,
    const VkImageCopy* p_regions
) {
    note_image_work();

    // Never inside a pass.
    if (!real_buffer(m_buffer, "an image copy")) {
        return;
    }

    vkCmdCopyImage(
        m_buffer, src_image, src_image_layout, dst_image, dst_image_layout, region_count, p_regions
    );
}

void NativeCommandEncoder::copy_image_to_buffer(
    VkImage src_image,
    VkImageLayout src_image_layout,
    VkBuffer dst_buffer,
    std::uint32_t region_count,
    const VkBufferImageCopy* p_regions
) {
    renderer::graph::require_recording();

    // Never inside a pass.
    if (!real_buffer(m_buffer, "an image to buffer copy")) {
        return;
    }

    vkCmdCopyImageToBuffer(
        m_buffer, src_image, src_image_layout, dst_buffer, region_count, p_regions
    );
}

void NativeCommandEncoder::dispatch(
    std::uint32_t group_count_x, std::uint32_t group_count_y, std::uint32_t group_count_z
) {
    note_image_work();

    // Never inside a pass.
    if (!real_buffer(m_buffer, "a dispatch")) {
        return;
    }

    vkCmdDispatch(m_buffer, group_count_x, group_count_y, group_count_z);
}

void NativeCommandEncoder::draw(
    std::uint32_t vertex_count,
    std::uint32_t instance_count,
    std::uint32_t first_vertex,
    std::uint32_t first_instance
) {
    note_image_work();
    // Run now, or by CommandTape::replay at the pass's end, on the recording thread.
    run_or_keep(
        m_buffer,
        [vertex_count, instance_count, first_vertex, first_instance](VkCommandBuffer cmd) {
            vkCmdDraw(cmd, vertex_count, instance_count, first_vertex, first_instance);
        }
    );
}

void NativeCommandEncoder::draw_indexed(
    std::uint32_t index_count,
    std::uint32_t instance_count,
    std::uint32_t first_index,
    std::int32_t vertex_offset,
    std::uint32_t first_instance
) {
    note_image_work();
    // Run now, or by CommandTape::replay at the pass's end, on the recording thread.
    run_or_keep(
        m_buffer,
        [index_count, instance_count, first_index, vertex_offset, first_instance](
            VkCommandBuffer cmd
        ) {
            vkCmdDrawIndexed(
                cmd, index_count, instance_count, first_index, vertex_offset, first_instance
            );
        }
    );
}

void NativeCommandEncoder::draw_indexed_indirect(
    VkBuffer buffer, VkDeviceSize offset, std::uint32_t draw_count, std::uint32_t stride
) {
    note_image_work();
    // Run now, or by CommandTape::replay at the pass's end, on the recording thread.
    run_or_keep(m_buffer, [buffer, offset, draw_count, stride](VkCommandBuffer cmd) {
        vkCmdDrawIndexedIndirect(cmd, buffer, offset, draw_count, stride);
    });
}

void NativeCommandEncoder::end_debug_utils_label() {
    // Run now, or by CommandTape::replay at the pass's end, on the recording thread.
    run_or_keep(m_buffer, [](VkCommandBuffer cmd) { vkCmdEndDebugUtilsLabelEXT(cmd); });
}

void NativeCommandEncoder::end_query(VkQueryPool query_pool, std::uint32_t query) {
    vkCmdEndQuery(m_buffer, query_pool, query);
}

bool NativeCommandEncoder::supports_end_debug_utils_label() {
    return vkCmdEndDebugUtilsLabelEXT != nullptr;
}

void NativeCommandEncoder::end_rendering() {
    // A pass ends in a real buffer.
    if (!real_buffer(m_buffer, "a pass's end")) {
        return;
    }

    vkCmdEndRendering(m_buffer);
}

void NativeCommandEncoder::execute_commands(
    std::uint32_t command_buffer_count, const VkCommandBuffer* p_command_buffers
) {
    // Never inside a pass.
    if (!real_buffer(m_buffer, "a secondary buffer's run")) {
        return;
    }

    vkCmdExecuteCommands(m_buffer, command_buffer_count, p_command_buffers);
}

// NOLINTNEXTLINE(readability-function-size): Mirrors the native Vulkan command signature.
void NativeCommandEncoder::pipeline_barrier(
    VkPipelineStageFlags src_stage_mask,
    VkPipelineStageFlags dst_stage_mask,
    VkDependencyFlags dependency_flags,
    std::uint32_t memory_barrier_count,
    const VkMemoryBarrier* p_memory_barriers,
    std::uint32_t buffer_memory_barrier_count,
    const VkBufferMemoryBarrier* p_buffer_memory_barriers,
    std::uint32_t image_memory_barrier_count,
    const VkImageMemoryBarrier* p_image_memory_barriers
) {
    // A tape keeps copies of the barriers.
    if (CommandTape* tape = CommandTape::of(m_buffer); tape != nullptr) {
        // Run by CommandTape::replay at the pass's end, on the recording thread.
        tape->keep([src_stage_mask,
                    dst_stage_mask,
                    dependency_flags,
                    memory = copy_of(p_memory_barriers, memory_barrier_count),
                    buffers = copy_of(p_buffer_memory_barriers, buffer_memory_barrier_count),
                    images = copy_of(p_image_memory_barriers, image_memory_barrier_count)](
                       VkCommandBuffer cmd
                   ) {
            vkCmdPipelineBarrier(
                cmd,
                src_stage_mask,
                dst_stage_mask,
                dependency_flags,
                static_cast<std::uint32_t>(memory.size()),
                memory.data(),
                static_cast<std::uint32_t>(buffers.size()),
                buffers.data(),
                static_cast<std::uint32_t>(images.size()),
                images.data()
            );
        });
        return;
    }

    vkCmdPipelineBarrier(
        m_buffer,
        src_stage_mask,
        dst_stage_mask,
        dependency_flags,
        memory_barrier_count,
        p_memory_barriers,
        buffer_memory_barrier_count,
        p_buffer_memory_barriers,
        image_memory_barrier_count,
        p_image_memory_barriers
    );
}

void NativeCommandEncoder::pipeline_barrier2(const VkDependencyInfo& dependency) {
    // A tape keeps copies of the barriers.
    if (CommandTape* tape = CommandTape::of(m_buffer); tape != nullptr) {
        // Run by CommandTape::replay at the pass's end, on the recording thread.
        tape->keep(
            [flags = dependency.dependencyFlags,
             memory = copy_of(dependency.pMemoryBarriers, dependency.memoryBarrierCount),
             buffers =
                 copy_of(dependency.pBufferMemoryBarriers, dependency.bufferMemoryBarrierCount),
             images = copy_of(dependency.pImageMemoryBarriers, dependency.imageMemoryBarrierCount)](
                VkCommandBuffer cmd
            ) {
                VkDependencyInfo kept{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                kept.dependencyFlags = flags;
                kept.memoryBarrierCount = static_cast<std::uint32_t>(memory.size());
                kept.pMemoryBarriers = memory.data();
                kept.bufferMemoryBarrierCount = static_cast<std::uint32_t>(buffers.size());
                kept.pBufferMemoryBarriers = buffers.data();
                kept.imageMemoryBarrierCount = static_cast<std::uint32_t>(images.size());
                kept.pImageMemoryBarriers = images.data();
                vkCmdPipelineBarrier2(cmd, &kept);
            }
        );
        return;
    }

    vkCmdPipelineBarrier2(m_buffer, &dependency);
}

void NativeCommandEncoder::push_constants(
    VkPipelineLayout layout,
    VkShaderStageFlags stage_flags,
    std::uint32_t offset,
    std::uint32_t size,
    const void* p_values
) {
    // A tape keeps a copy of the values.
    if (CommandTape* tape = CommandTape::of(m_buffer); tape != nullptr) {
        const auto* bytes = static_cast<const std::byte*>(p_values);

        // Run by CommandTape::replay at the pass's end, on the recording thread.
        tape->keep(
            [layout, stage_flags, offset, values = copy_of(bytes, size)](VkCommandBuffer cmd) {
                vkCmdPushConstants(
                    cmd,
                    layout,
                    stage_flags,
                    offset,
                    static_cast<std::uint32_t>(values.size()),
                    values.data()
                );
            }
        );
        return;
    }

    vkCmdPushConstants(m_buffer, layout, stage_flags, offset, size, p_values);
}

void NativeCommandEncoder::reset_query_pool(
    VkQueryPool query_pool, std::uint32_t first_query, std::uint32_t query_count
) {
    // Never inside a pass.
    if (!real_buffer(m_buffer, "a query pool reset")) {
        return;
    }

    vkCmdResetQueryPool(m_buffer, query_pool, first_query, query_count);
}

// NOLINTNEXTLINE(readability-function-size): Mirrors the native Vulkan command signature.
void NativeCommandEncoder::resolve_image(
    VkImage src_image,
    VkImageLayout src_image_layout,
    VkImage dst_image,
    VkImageLayout dst_image_layout,
    std::uint32_t region_count,
    const VkImageResolve* p_regions
) {
    note_image_work();

    // Never inside a pass.
    if (!real_buffer(m_buffer, "a resolve")) {
        return;
    }

    vkCmdResolveImage(
        m_buffer, src_image, src_image_layout, dst_image, dst_image_layout, region_count, p_regions
    );
}

void NativeCommandEncoder::set_blend_constants(const float blend_constants[4]) {
    // Run now, or by CommandTape::replay at the pass's end, on the recording thread.
    run_or_keep(
        m_buffer,
        [r = blend_constants[0],
         g = blend_constants[1],
         b = blend_constants[2],
         a = blend_constants[3]](VkCommandBuffer cmd) {
            const float kept[4] = {r, g, b, a};
            vkCmdSetBlendConstants(cmd, kept);
        }
    );
}

void NativeCommandEncoder::set_checkpoint(const void* p_checkpoint_marker) {
    // Run now, or by CommandTape::replay at the pass's end, on the recording thread.
    run_or_keep(m_buffer, [p_checkpoint_marker](VkCommandBuffer cmd) {
        vkCmdSetCheckpointNV(cmd, p_checkpoint_marker);
    });
}

bool NativeCommandEncoder::supports_set_checkpoint() {
    return vkCmdSetCheckpointNV != nullptr;
}

void NativeCommandEncoder::set_cull_mode(VkCullModeFlags cull_mode) {
    // Run now, or by CommandTape::replay at the pass's end, on the recording thread.
    run_or_keep(m_buffer, [cull_mode](VkCommandBuffer cmd) { vkCmdSetCullMode(cmd, cull_mode); });
}

void NativeCommandEncoder::set_depth_compare_op(VkCompareOp depth_compare_op) {
    // Run now, or by CommandTape::replay at the pass's end, on the recording thread.
    run_or_keep(m_buffer, [depth_compare_op](VkCommandBuffer cmd) {
        vkCmdSetDepthCompareOp(cmd, depth_compare_op);
    });
}

void NativeCommandEncoder::set_depth_test_enable(VkBool32 depth_test_enable) {
    // Run now, or by CommandTape::replay at the pass's end, on the recording thread.
    run_or_keep(m_buffer, [depth_test_enable](VkCommandBuffer cmd) {
        vkCmdSetDepthTestEnable(cmd, depth_test_enable);
    });
}

void NativeCommandEncoder::set_depth_write_enable(VkBool32 depth_write_enable) {
    // Run now, or by CommandTape::replay at the pass's end, on the recording thread.
    run_or_keep(m_buffer, [depth_write_enable](VkCommandBuffer cmd) {
        vkCmdSetDepthWriteEnable(cmd, depth_write_enable);
    });
}

void NativeCommandEncoder::set_front_face(VkFrontFace front_face) {
    // Run now, or by CommandTape::replay at the pass's end, on the recording thread.
    run_or_keep(m_buffer, [front_face](VkCommandBuffer cmd) {
        vkCmdSetFrontFace(cmd, front_face);
    });
}

void NativeCommandEncoder::set_scissor(
    std::uint32_t first_scissor, std::uint32_t scissor_count, const VkRect2D* p_scissors
) {
    // A tape keeps a copy of the rectangles.
    if (CommandTape* tape = CommandTape::of(m_buffer); tape != nullptr) {
        // Run by CommandTape::replay at the pass's end, on the recording thread.
        tape->keep([first_scissor,
                    scissors = copy_of(p_scissors, scissor_count)](VkCommandBuffer cmd) {
            vkCmdSetScissor(
                cmd, first_scissor, static_cast<std::uint32_t>(scissors.size()), scissors.data()
            );
        });
        return;
    }

    vkCmdSetScissor(m_buffer, first_scissor, scissor_count, p_scissors);
}

void NativeCommandEncoder::set_stencil_compare_mask(
    VkStencilFaceFlags face_mask, std::uint32_t compare_mask
) {
    // Run now, or by CommandTape::replay at the pass's end, on the recording thread.
    run_or_keep(m_buffer, [face_mask, compare_mask](VkCommandBuffer cmd) {
        vkCmdSetStencilCompareMask(cmd, face_mask, compare_mask);
    });
}

void NativeCommandEncoder::set_stencil_op(
    VkStencilFaceFlags face_mask,
    VkStencilOp fail_op,
    VkStencilOp pass_op,
    VkStencilOp depth_fail_op,
    VkCompareOp compare_op
) {
    // Run now, or by CommandTape::replay at the pass's end, on the recording thread.
    run_or_keep(
        m_buffer, [face_mask, fail_op, pass_op, depth_fail_op, compare_op](VkCommandBuffer cmd) {
            vkCmdSetStencilOp(cmd, face_mask, fail_op, pass_op, depth_fail_op, compare_op);
        }
    );
}

void NativeCommandEncoder::set_stencil_reference(
    VkStencilFaceFlags face_mask, std::uint32_t reference
) {
    // Run now, or by CommandTape::replay at the pass's end, on the recording thread.
    run_or_keep(m_buffer, [face_mask, reference](VkCommandBuffer cmd) {
        vkCmdSetStencilReference(cmd, face_mask, reference);
    });
}

void NativeCommandEncoder::set_stencil_test_enable(VkBool32 stencil_test_enable) {
    // Run now, or by CommandTape::replay at the pass's end, on the recording thread.
    run_or_keep(m_buffer, [stencil_test_enable](VkCommandBuffer cmd) {
        vkCmdSetStencilTestEnable(cmd, stencil_test_enable);
    });
}

void NativeCommandEncoder::set_stencil_write_mask(
    VkStencilFaceFlags face_mask, std::uint32_t write_mask
) {
    // Run now, or by CommandTape::replay at the pass's end, on the recording thread.
    run_or_keep(m_buffer, [face_mask, write_mask](VkCommandBuffer cmd) {
        vkCmdSetStencilWriteMask(cmd, face_mask, write_mask);
    });
}

void NativeCommandEncoder::set_viewport(
    std::uint32_t first_viewport, std::uint32_t viewport_count, const VkViewport* p_viewports
) {
    // A tape keeps a copy of the viewports.
    if (CommandTape* tape = CommandTape::of(m_buffer); tape != nullptr) {
        // Run by CommandTape::replay at the pass's end, on the recording thread.
        tape->keep([first_viewport,
                    viewports = copy_of(p_viewports, viewport_count)](VkCommandBuffer cmd) {
            vkCmdSetViewport(
                cmd, first_viewport, static_cast<std::uint32_t>(viewports.size()), viewports.data()
            );
        });
        return;
    }

    vkCmdSetViewport(m_buffer, first_viewport, viewport_count, p_viewports);
}

void NativeCommandEncoder::write_buffer_marker(
    VkPipelineStageFlagBits pipeline_stage,
    VkBuffer dst_buffer,
    VkDeviceSize dst_offset,
    std::uint32_t marker
) {
    // Run now, or by CommandTape::replay at the pass's end, on the recording thread.
    run_or_keep(m_buffer, [pipeline_stage, dst_buffer, dst_offset, marker](VkCommandBuffer cmd) {
        vkCmdWriteBufferMarkerAMD(cmd, pipeline_stage, dst_buffer, dst_offset, marker);
    });
}

bool NativeCommandEncoder::supports_write_buffer_marker() {
    return vkCmdWriteBufferMarkerAMD != nullptr;
}

void NativeCommandEncoder::write_timestamp(
    VkPipelineStageFlagBits pipeline_stage, VkQueryPool query_pool, std::uint32_t query
) {
    // Run now, or by CommandTape::replay at the pass's end, on the recording thread.
    run_or_keep(m_buffer, [pipeline_stage, query_pool, query](VkCommandBuffer cmd) {
        vkCmdWriteTimestamp(cmd, pipeline_stage, query_pool, query);
    });
}

}  // namespace openrac::vk
