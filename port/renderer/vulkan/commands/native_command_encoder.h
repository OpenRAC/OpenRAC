// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Native command lowering for graph executors and backend instrumentation.
#pragma once

#include <cstdint>
#include <functional>
#include <vector>
#include <volk.h>

namespace openrac::vkgl {

// The commands of one pass kept on the CPU and recorded into the frame's own buffer at the pass's
// end (vk-pass-tape), in place of a secondary buffer: Adreno before 650 turns its low-resolution Z
// off for a pass run from a secondary buffer. An encoder given handle() keeps the commands here.
class CommandTape {
public:
    // The stand-in command buffer an encoder keeps commands for; never passed to Vulkan.
    [[nodiscard]] VkCommandBuffer handle();

    // The tape `buffer` stands in for, or null for a real command buffer.
    [[nodiscard]] static CommandTape* of(VkCommandBuffer buffer);

    // Keeps one command, run on the buffer replay() is given.
    void keep(std::function<void(VkCommandBuffer)> command);

    // Records the kept commands into `buffer` in their order, then forgets them.
    void replay(VkCommandBuffer buffer);

    // Forgets the kept commands unrun.
    void clear();

private:
    // The kept commands, in the order they were kept.
    std::vector<std::function<void(VkCommandBuffer)>> m_commands;
};

// Vulkan lowering for one already-open native command buffer. This is the boundary
// for native backend commands; graph clients record renderer::graph::CommandBuffer.
class NativeCommandEncoder {
public:
    // Wraps `buffer`, an open command buffer or a tape's handle(). The encoder does not own it.
    explicit NativeCommandEncoder(VkCommandBuffer buffer) : m_buffer(buffer) {}

    // Tracks potentially image-writing work on the recording thread, including deferred clears.
    static void note_image_work();
    // Returns how many times note_image_work has run on this thread.
    [[nodiscard]] static std::uint64_t image_work_count();

    // Records `vkCmdBeginDebugUtilsLabelEXT`, or keeps it when the buffer is a tape.
    void begin_debug_utils_label(const VkDebugUtilsLabelEXT* p_label_info);
    // Records `vkCmdBeginQuery` with no tape check, so the buffer must be a real one.
    void begin_query(VkQueryPool query_pool, std::uint32_t query);
    // True when the driver has `vkCmdBeginDebugUtilsLabelEXT`.
    [[nodiscard]] static bool supports_begin_debug_utils_label();
    // Records `vkCmdBeginRendering`. A tape cannot keep it: on one it logs an error and records
    // nothing.
    void begin_rendering(const VkRenderingInfo* p_rendering_info);
    // Records `vkCmdBindDescriptorSets`, or keeps it when the buffer is a tape.
    void bind_descriptor_sets(
        VkPipelineBindPoint pipeline_bind_point,
        VkPipelineLayout layout,
        std::uint32_t first_set,
        std::uint32_t descriptor_set_count,
        const VkDescriptorSet* p_descriptor_sets,
        std::uint32_t dynamic_offset_count,
        const std::uint32_t* p_dynamic_offsets
    );
    // Records `vkCmdBindIndexBuffer`, or keeps it when the buffer is a tape.
    void bind_index_buffer(VkBuffer buffer, VkDeviceSize offset, VkIndexType index_type);
    // Records `vkCmdBindPipeline`, or keeps it when the buffer is a tape.
    void bind_pipeline(VkPipelineBindPoint pipeline_bind_point, VkPipeline pipeline);
    // Records `vkCmdBindVertexBuffers`, or keeps it when the buffer is a tape.
    void bind_vertex_buffers(
        std::uint32_t first_binding,
        std::uint32_t binding_count,
        const VkBuffer* p_buffers,
        const VkDeviceSize* p_offsets
    );
    // Records `vkCmdBlitImage`. A tape cannot keep it: on one it logs an error and records nothing.
    // Counts as image work.
    void blit_image(
        VkImage src_image,
        VkImageLayout src_image_layout,
        VkImage dst_image,
        VkImageLayout dst_image_layout,
        std::uint32_t region_count,
        const VkImageBlit* p_regions,
        VkFilter filter
    );
    // Records `vkCmdBuildAccelerationStructuresKHR`. A tape cannot keep it: on one it logs an error
    // and records nothing.
    void build_acceleration_structures(
        std::uint32_t count,
        const VkAccelerationStructureBuildGeometryInfoKHR* infos,
        const VkAccelerationStructureBuildRangeInfoKHR* const* ranges
    );
    // Records `vkCmdClearAttachments`, or keeps it when the buffer is a tape. Counts as image work.
    void clear_attachments(
        std::uint32_t attachment_count,
        const VkClearAttachment* p_attachments,
        std::uint32_t rect_count,
        const VkClearRect* p_rects
    );
    // Records `vkCmdClearColorImage`. A tape cannot keep it: on one it logs an error and records
    // nothing. Counts as image work.
    void clear_color_image(
        VkImage image,
        VkImageLayout image_layout,
        const VkClearColorValue* p_color,
        std::uint32_t range_count,
        const VkImageSubresourceRange* p_ranges
    );
    // Records `vkCmdClearDepthStencilImage`. A tape cannot keep it: on one it logs an error and
    // records nothing. Counts as image work.
    void clear_depth_stencil_image(
        VkImage image,
        VkImageLayout image_layout,
        const VkClearDepthStencilValue* p_depth_stencil,
        std::uint32_t range_count,
        const VkImageSubresourceRange* p_ranges
    );
    // Records `vkCmdCopyBuffer`. A tape cannot keep it: on one it logs an error and records
    // nothing.
    void copy_buffer(
        VkBuffer src_buffer,
        VkBuffer dst_buffer,
        std::uint32_t region_count,
        const VkBufferCopy* p_regions
    );
    // Records `vkCmdCopyBufferToImage`. A tape cannot keep it: on one it logs an error and records
    // nothing. Counts as image work.
    void copy_buffer_to_image(
        VkBuffer src_buffer,
        VkImage dst_image,
        VkImageLayout dst_image_layout,
        std::uint32_t region_count,
        const VkBufferImageCopy* p_regions
    );
    // Records `vkCmdCopyImage`. A tape cannot keep it: on one it logs an error and records nothing.
    // Counts as image work.
    void copy_image(
        VkImage src_image,
        VkImageLayout src_image_layout,
        VkImage dst_image,
        VkImageLayout dst_image_layout,
        std::uint32_t region_count,
        const VkImageCopy* p_regions
    );
    // Records `vkCmdCopyImageToBuffer`. A tape cannot keep it: on one it logs an error and records
    // nothing.
    void copy_image_to_buffer(
        VkImage src_image,
        VkImageLayout src_image_layout,
        VkBuffer dst_buffer,
        std::uint32_t region_count,
        const VkBufferImageCopy* p_regions
    );
    // Records `vkCmdDispatch`. A tape cannot keep it: on one it logs an error and records nothing.
    // Counts as image work.
    void dispatch(
        std::uint32_t group_count_x, std::uint32_t group_count_y, std::uint32_t group_count_z
    );
    // Records `vkCmdDraw`, or keeps it when the buffer is a tape. Counts as image work.
    void draw(
        std::uint32_t vertex_count,
        std::uint32_t instance_count,
        std::uint32_t first_vertex,
        std::uint32_t first_instance
    );
    // Records `vkCmdDrawIndexed`, or keeps it when the buffer is a tape. Counts as image work.
    void draw_indexed(
        std::uint32_t index_count,
        std::uint32_t instance_count,
        std::uint32_t first_index,
        std::int32_t vertex_offset,
        std::uint32_t first_instance
    );
    // Records `vkCmdDrawIndexedIndirect`, or keeps it when the buffer is a tape. Counts as image
    // work.
    void draw_indexed_indirect(
        VkBuffer buffer, VkDeviceSize offset, std::uint32_t draw_count, std::uint32_t stride
    );
    // Records `vkCmdEndDebugUtilsLabelEXT`, or keeps it when the buffer is a tape.
    void end_debug_utils_label();
    // Records `vkCmdEndQuery` with no tape check, so the buffer must be a real one.
    void end_query(VkQueryPool query_pool, std::uint32_t query);
    // True when the driver has `vkCmdEndDebugUtilsLabelEXT`.
    [[nodiscard]] static bool supports_end_debug_utils_label();
    // Records `vkCmdEndRendering`. A tape cannot keep it: on one it logs an error and records
    // nothing.
    void end_rendering();
    // Records `vkCmdExecuteCommands`. A tape cannot keep it: on one it logs an error and records
    // nothing.
    void execute_commands(
        std::uint32_t command_buffer_count, const VkCommandBuffer* p_command_buffers
    );
    // Records `vkCmdPipelineBarrier`, or keeps it when the buffer is a tape.
    void pipeline_barrier(
        VkPipelineStageFlags src_stage_mask,
        VkPipelineStageFlags dst_stage_mask,
        VkDependencyFlags dependency_flags,
        std::uint32_t memory_barrier_count,
        const VkMemoryBarrier* p_memory_barriers,
        std::uint32_t buffer_memory_barrier_count,
        const VkBufferMemoryBarrier* p_buffer_memory_barriers,
        std::uint32_t image_memory_barrier_count,
        const VkImageMemoryBarrier* p_image_memory_barriers
    );
    // Records `vkCmdPipelineBarrier2`, or keeps it when the buffer is a tape.
    void pipeline_barrier2(const VkDependencyInfo& dependency);
    // Records `vkCmdPushConstants`, or keeps it when the buffer is a tape.
    void push_constants(
        VkPipelineLayout layout,
        VkShaderStageFlags stage_flags,
        std::uint32_t offset,
        std::uint32_t size,
        const void* p_values
    );
    // Records `vkCmdResetQueryPool`. A tape cannot keep it: on one it logs an error and records
    // nothing.
    void reset_query_pool(
        VkQueryPool query_pool, std::uint32_t first_query, std::uint32_t query_count
    );
    // Records `vkCmdResolveImage`. A tape cannot keep it: on one it logs an error and records
    // nothing. Counts as image work.
    void resolve_image(
        VkImage src_image,
        VkImageLayout src_image_layout,
        VkImage dst_image,
        VkImageLayout dst_image_layout,
        std::uint32_t region_count,
        const VkImageResolve* p_regions
    );
    // Records `vkCmdSetBlendConstants`, or keeps it when the buffer is a tape.
    void set_blend_constants(const float blend_constants[4]);
    // Records `vkCmdSetCheckpointNV`, or keeps it when the buffer is a tape.
    void set_checkpoint(const void* p_checkpoint_marker);
    // True when the driver has `vkCmdSetCheckpointNV`.
    [[nodiscard]] static bool supports_set_checkpoint();
    // Records `vkCmdSetCullMode`, or keeps it when the buffer is a tape.
    void set_cull_mode(VkCullModeFlags cull_mode);
    // Records `vkCmdSetDepthCompareOp`, or keeps it when the buffer is a tape.
    void set_depth_compare_op(VkCompareOp depth_compare_op);
    // Records `vkCmdSetDepthTestEnable`, or keeps it when the buffer is a tape.
    void set_depth_test_enable(VkBool32 depth_test_enable);
    // Records `vkCmdSetDepthWriteEnable`, or keeps it when the buffer is a tape.
    void set_depth_write_enable(VkBool32 depth_write_enable);
    // Records `vkCmdSetFrontFace`, or keeps it when the buffer is a tape.
    void set_front_face(VkFrontFace front_face);
    // Records `vkCmdSetScissor`, or keeps it when the buffer is a tape.
    void set_scissor(
        std::uint32_t first_scissor, std::uint32_t scissor_count, const VkRect2D* p_scissors
    );
    // Records `vkCmdSetStencilCompareMask`, or keeps it when the buffer is a tape.
    void set_stencil_compare_mask(VkStencilFaceFlags face_mask, std::uint32_t compare_mask);
    // Records `vkCmdSetStencilOp`, or keeps it when the buffer is a tape.
    void set_stencil_op(
        VkStencilFaceFlags face_mask,
        VkStencilOp fail_op,
        VkStencilOp pass_op,
        VkStencilOp depth_fail_op,
        VkCompareOp compare_op
    );
    // Records `vkCmdSetStencilReference`, or keeps it when the buffer is a tape.
    void set_stencil_reference(VkStencilFaceFlags face_mask, std::uint32_t reference);
    // Records `vkCmdSetStencilTestEnable`, or keeps it when the buffer is a tape.
    void set_stencil_test_enable(VkBool32 stencil_test_enable);
    // Records `vkCmdSetStencilWriteMask`, or keeps it when the buffer is a tape.
    void set_stencil_write_mask(VkStencilFaceFlags face_mask, std::uint32_t write_mask);
    // Records `vkCmdSetViewport`, or keeps it when the buffer is a tape.
    void set_viewport(
        std::uint32_t first_viewport, std::uint32_t viewport_count, const VkViewport* p_viewports
    );
    // Records `vkCmdWriteBufferMarkerAMD`, or keeps it when the buffer is a tape.
    void write_buffer_marker(
        VkPipelineStageFlagBits pipeline_stage,
        VkBuffer dst_buffer,
        VkDeviceSize dst_offset,
        std::uint32_t marker
    );
    // True when the driver has `vkCmdWriteBufferMarkerAMD`.
    [[nodiscard]] static bool supports_write_buffer_marker();
    // Records `vkCmdWriteTimestamp`, or keeps it when the buffer is a tape.
    void write_timestamp(
        VkPipelineStageFlagBits pipeline_stage, VkQueryPool query_pool, std::uint32_t query
    );

private:
    // The buffer commands go to, or a tape's stand-in handle. Not owned.
    VkCommandBuffer m_buffer;
};

}  // namespace openrac::vkgl
