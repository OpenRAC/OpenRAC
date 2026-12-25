// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// polaris/gpu carried out with Vulkan. gpu_resources.cpp has what is made and freed,
// gpu_immediate.cpp the draws of record() callbacks and gpu_draws.cpp whole passes.

#pragma once

#include "polaris/gpu/backend.h"

namespace openrac::renderer::gpu::vulkan {

// The one backend object. What it makes lives in the Vulkan context.
class VulkanBackend final : public Backend {
public:
    [[nodiscard]] DeviceInfo info() const override;
    [[nodiscard]] Limits limits() const override;
    [[nodiscard]] bool takes(Format format) const override;
    [[nodiscard]] int samples_for(int wanted) const override;
    void finish() override;
    [[nodiscard]] unsigned make_program(const ProgramSource& source, std::string& log) override;
    void free_program(unsigned program) override;
    void use_program(unsigned program) override;
    [[nodiscard]] std::optional<std::size_t> constant_place(
        unsigned program, std::string_view name, std::size_t size
    ) const override;
    [[nodiscard]] int place_of(unsigned program, const char* name) const override;
    void set_constant(unsigned program, int place, std::span<const std::byte> values) override;
    [[nodiscard]] unsigned make_buffer() override;
    void write_buffer(
        unsigned buffer, const std::byte* bytes, std::size_t size, Usage usage
    ) override;
    void update_buffer(
        unsigned buffer, std::size_t offset, std::span<const std::byte> bytes
    ) override;
    void free_buffer(unsigned buffer) override;
    [[nodiscard]] unsigned make_texture() override;
    bool write_texture(
        unsigned texture,
        const TextureDesc& desc,
        std::span<const std::span<const std::byte>> levels
    ) override;
    void update_texture(
        unsigned texture, const Rect& area, std::span<const std::byte> pixels
    ) override;
    void copy_to_texture(unsigned framebuffer, unsigned texture, int width, int height) override;
    void view_buffer(unsigned texture, Format format, unsigned buffer) override;
    void set_wrap(unsigned texture, Wrap across, Wrap down) override;
    void set_filter(unsigned texture, Filter enlarged, Filter reduced) override;
    void set_anisotropy(unsigned texture, float samples) override;
    void free_texture(unsigned texture) override;
    [[nodiscard]] unsigned make_surface(Format format, int width, int height, int samples) override;
    void free_surface(unsigned surface) override;
    [[nodiscard]] unsigned make_framebuffer(const Attachments& pictures) override;
    void free_framebuffer(unsigned framebuffer) override;
    void read(unsigned framebuffer, const Rect& area, bool floats, void* pixels) override;
    void set_framebuffer(unsigned framebuffer) override;
    void set_area(const Rect& area) override;
    void keep_inside(const std::optional<Rect>& area) override;
    [[nodiscard]] unsigned target_framebuffer() const override;
    [[nodiscard]] Rect target_area() const override;
    [[nodiscard]] int samples_of(unsigned framebuffer) const override;
    void attach_depth(unsigned framebuffer, unsigned texture) override;
    void clear(const Clear& values) override;
    void drop(unsigned framebuffer, std::uint8_t pictures) override;
    void copy(const Copy& what) override;
    void set_draw_state(const DrawState& state) override;
    void set_depth_clamp(bool on) override;
    void set_precise_depth(bool on) override;
    void set_wireframe(bool on) override;
    void use_texture(unsigned slot, unsigned texture) override;
    void use_texels(unsigned slot, unsigned records) override;
    void use_storage(unsigned slot, unsigned buffer) override;
    [[nodiscard]] unsigned make_inputs() override;
    void write_inputs(
        unsigned inputs, std::span<const VertexStream> streams, unsigned indices
    ) override;
    void free_inputs(unsigned inputs) override;
    void use_inputs(unsigned inputs) override;
    void use_indices(unsigned indices) override;
    void draw_vertices(
        Topology topology, unsigned first, unsigned count, unsigned instances
    ) override;
    void draw_indices(unsigned first, unsigned count, IndexType type, unsigned instances) override;
    void dispatch(unsigned x, unsigned y, unsigned z) override;
    void finish_writes() override;
    float prepare_draws(double seconds, Prepare wanted) override;
    [[nodiscard]] bool wants_programs() const override;
    void programs_made() override;
    void prepare_enhanced(bool on) override;
    void record_draws(unsigned framebuffer, const Rect& area, std::span<const Draw> draws) override;
    void clear_stencil(unsigned framebuffer, const Rect& area) override;
    void clear_whole(
        unsigned framebuffer, const std::array<float, 4>& colour, std::optional<float> depth
    ) override;
};

// Returns it, for vk::open().
[[nodiscard]] Backend& the_backend();

}  // namespace openrac::renderer::gpu::vulkan
