// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What a graphics backend does for polaris/gpu. A backend is one class made from Backend, in a
// folder of its own (polaris/backends/vulkan). Only polaris/gpu calls it.
//
// It keeps programs, buffers, textures and the like by name: a number above 0, where 0 is none.
// What the other headers of this folder say about a function counts for the one here as well.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "polaris/gpu/buffer.h"
#include "polaris/gpu/device.h"
#include "polaris/gpu/submit.h"
#include "polaris/gpu/texture.h"
#include "polaris/gpu/topology.h"

namespace openrac::renderer::gpu {

struct Attachments;
struct Clear;
struct Copy;
struct Draw;
struct DrawState;
struct Rect;
struct VertexStream;

// The sources of a program: a vertex and a fragment shader, or a compute shader.
struct ProgramSource {
    std::string_view name;  // For its errors.
    std::string_view vertex{};
    std::string_view fragment{};
    std::string_view compute{};
    ProgramUse use = ProgramUse::Always;
    // Made before a level asks for it: the program does not build, and says nothing, unless
    // wants_programs() waits for it.
    bool ahead = false;
};

// One graphics API.
class Backend {
public:
    Backend() = default;
    virtual ~Backend() = default;
    Backend(const Backend&) = delete;
    Backend& operator=(const Backend&) = delete;
    Backend(Backend&&) = delete;
    Backend& operator=(Backend&&) = delete;

    // ---- The device (device.h) ----

    [[nodiscard]] virtual DeviceInfo info() const = 0;
    [[nodiscard]] virtual Limits limits() const = 0;
    [[nodiscard]] virtual bool takes(Format format) const = 0;
    [[nodiscard]] virtual int samples_for(int wanted) const = 0;
    virtual void finish() = 0;

    // ---- Programs (program.h) ----

    // Builds a program. Returns 0 when it does not build, with the reason in `log`; a program that
    // does may leave a warning there.
    [[nodiscard]] virtual unsigned make_program(const ProgramSource& source, std::string& log) = 0;
    virtual void free_program(unsigned program) = 0;
    virtual void use_program(unsigned program) = 0;

    // Returns where uniform `name` of `program`, `size` bytes long, is in its block; nothing when
    // the program has no such uniform.
    [[nodiscard]] virtual std::optional<std::size_t> constant_place(
        unsigned program, std::string_view name, std::size_t size
    ) const = 0;

    // Returns where the constant or the sampler `name` of `program` is; -1 when it has none.
    [[nodiscard]] virtual int place_of(unsigned program, const char* name) const = 0;

    // Sets what is at `place` of `program` to `values`: one value, or an array's elements one after
    // another. A sampler takes its texture slot. Nothing happens at -1.
    virtual void set_constant(unsigned program, int place, std::span<const std::byte> values) = 0;

    // ---- Buffers (buffer.h) ----

    [[nodiscard]] virtual unsigned make_buffer() = 0;

    // Makes `buffer` hold `size` bytes: those at `bytes`, or for null what the GPU writes later.
    virtual void write_buffer(
        unsigned buffer, const std::byte* bytes, std::size_t size, Usage usage
    ) = 0;
    virtual void update_buffer(
        unsigned buffer, std::size_t offset, std::span<const std::byte> bytes
    ) = 0;
    virtual void free_buffer(unsigned buffer) = 0;

    // ---- Textures (texture.h) ----

    [[nodiscard]] virtual unsigned make_texture() = 0;

    // Makes `texture` anew from the picture and its smaller copies in `levels`, or without pixels
    // when there are none. Returns false when the device takes no such texture.
    virtual bool write_texture(
        unsigned texture,
        const TextureDesc& desc,
        std::span<const std::span<const std::byte>> levels
    ) = 0;
    virtual void update_texture(
        unsigned texture, const Rect& area, std::span<const std::byte> pixels
    ) = 0;

    // Copies the lower left `width` x `height` pixels of `framebuffer`'s colour into `texture`.
    virtual void copy_to_texture(unsigned framebuffer, unsigned texture, int width, int height) = 0;

    // Makes `texture` show the shaders `buffer` as a row of texels in `format`.
    virtual void view_buffer(unsigned texture, Format format, unsigned buffer) = 0;
    virtual void set_wrap(unsigned texture, Wrap across, Wrap down) = 0;
    virtual void set_filter(unsigned texture, Filter enlarged, Filter reduced) = 0;
    virtual void set_anisotropy(unsigned texture, float samples) = 0;
    virtual void free_texture(unsigned texture) = 0;

    // ---- Framebuffers (framebuffer.h) ----

    // Returns 0 when the device makes no such surface.
    [[nodiscard]] virtual unsigned make_surface(
        Format format, int width, int height, int samples
    ) = 0;
    virtual void free_surface(unsigned surface) = 0;

    // Returns 0 when the device cannot draw into these pictures together.
    [[nodiscard]] virtual unsigned make_framebuffer(const Attachments& pictures) = 0;
    virtual void free_framebuffer(unsigned framebuffer) = 0;

    // Copies the colour in `area` of `framebuffer` to `pixels`, as bytes or as floats.
    virtual void read(unsigned framebuffer, const Rect& area, bool floats, void* pixels) = 0;

    // ---- The target (target.h) ----

    virtual void set_framebuffer(unsigned framebuffer) = 0;
    virtual void set_area(const Rect& area) = 0;
    virtual void keep_inside(const std::optional<Rect>& area) = 0;
    [[nodiscard]] virtual unsigned target_framebuffer() const = 0;
    [[nodiscard]] virtual Rect target_area() const = 0;
    [[nodiscard]] virtual int samples_of(unsigned framebuffer) const = 0;
    virtual void attach_depth(unsigned framebuffer, unsigned texture) = 0;
    virtual void clear(const Clear& values) = 0;
    virtual void drop(unsigned framebuffer, std::uint8_t pictures) = 0;
    virtual void copy(const Copy& what) = 0;

    // ---- How and what draws read (draw_state.h, slots.h, vertex_inputs.h) ----

    virtual void set_draw_state(const DrawState& state) = 0;
    virtual void set_depth_clamp(bool on) = 0;
    virtual void set_precise_depth(bool on) = 0;
    virtual void set_wireframe(bool on) = 0;
    virtual void use_texture(unsigned slot, unsigned texture) = 0;
    virtual void use_texels(unsigned slot, unsigned records) = 0;
    virtual void use_storage(unsigned slot, unsigned buffer) = 0;
    [[nodiscard]] virtual unsigned make_inputs() = 0;
    virtual void write_inputs(
        unsigned inputs, std::span<const VertexStream> streams, unsigned indices
    ) = 0;
    virtual void free_inputs(unsigned inputs) = 0;
    virtual void use_inputs(unsigned inputs) = 0;
    virtual void use_indices(unsigned indices) = 0;

    // ---- The draws (submit.h) ----

    virtual void draw_vertices(
        Topology topology, unsigned first, unsigned count, unsigned instances
    ) = 0;
    virtual void draw_indices(
        unsigned first, unsigned count, IndexType type, unsigned instances
    ) = 0;
    virtual void dispatch(unsigned x, unsigned y, unsigned z) = 0;
    virtual void finish_writes() = 0;
    virtual float prepare_draws(double seconds, Prepare wanted) = 0;
    virtual void prepare_enhanced(bool on) = 0;

    // Whether programs the project's own runs drew with were never made on this machine. The
    // caller then offers it every program (ProgramSource::ahead), waits for prepare_draws() and
    // calls programs_made().
    [[nodiscard]] virtual bool wants_programs() const = 0;
    virtual void programs_made() = 0;

    // ---- Whole passes (draw.h). They leave what the functions above set as it was. ----

    // Records `draws` into part `area` of `framebuffer`, inside the pass that is open on it.
    virtual void record_draws(
        unsigned framebuffer, const Rect& area, std::span<const Draw> draws
    ) = 0;

    // Sets the stencil in `area` of `framebuffer` to 0, inside the pass that is open on it.
    virtual void clear_stencil(unsigned framebuffer, const Rect& area) = 0;

    // Fills the colour of `framebuffer` with `colour`, and its depth with `depth` if given.
    virtual void clear_whole(
        unsigned framebuffer, const std::array<float, 4>& colour, std::optional<float> depth
    ) = 0;
};

// Returns the backend of the open device. There must be one (ready()).
[[nodiscard]] Backend& backend();

// Makes `opened` the backend, or none for null. The backend calls it as its device opens and closes.
void set_backend(Backend* opened);

}  // namespace openrac::renderer::gpu
