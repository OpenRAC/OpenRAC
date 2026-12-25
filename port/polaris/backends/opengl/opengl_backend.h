// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// polaris/gpu carried out with OpenGL. opengl.cpp opens the context, resources.cpp makes buffers,
// textures and framebuffers, programs.cpp programs, executables.cpp what the context links
// for them, draws.cpp draws, and rehearsal.cpp draws ahead what earlier runs drew.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "polaris/backends/opengl/calls.h"
#include "polaris/backends/opengl/dialect.h"
#include "polaris/backends/opengl/drawn_before.h"
#include "polaris/backends/opengl/gpu_timer.h"
#include "polaris/backends/opengl/program_cache.h"
#include "polaris/backends/opengl/program_info.h"
#include "polaris/backends/opengl/state.h"
#include "polaris/gpu/backend.h"
#include "polaris/gpu/format.h"

namespace openrac::renderer::gpu::opengl {

// The backend of one context, which must be current whenever a function is called. The names it
// gives out are the context's own.
class OpenGlBackend final : public Backend {
public:
    // Loads the current context's functions and reads what it can do. Built programs are kept in
    // the folder `programs`; empty for none. False, with `error` set, when a function is missing.
    bool start(Loader load, const std::filesystem::path& programs, std::string& error);

    // Frees what the backend made for itself.
    void stop();

    // The backend's part of stats::GpuHooks, for a context that can time.
    [[nodiscard]] bool can_time() const;
    bool begin_timing(std::uint64_t serial, int section);
    void end_timing();
    void read_times();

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

    // OpenGL draws the Classic graphics alone.
    void prepare_enhanced(bool /*on*/) override {}

    [[nodiscard]] bool wants_programs() const override { return false; }

    void programs_made() override {}

    void record_draws(unsigned framebuffer, const Rect& area, std::span<const Draw> draws) override;
    void clear_stencil(unsigned framebuffer, const Rect& area) override;
    void clear_whole(
        unsigned framebuffer, const std::array<float, 4>& colour, std::optional<float> depth
    ) override;

private:
    // A picture that is drawn into: a surface, or a texture with one sample a pixel.
    struct Picture {
        Format format = Format::Rgba8;
        int samples = 1;
    };

    // The buffers of a Geometry, by name.
    struct Mesh {
        const VertexLayout* layout = nullptr;
        unsigned vertices = 0;
        unsigned indices = 0;

        bool operator==(const Mesh&) const = default;
    };

    // What must stay the same for the driver to need nothing new, by the names of the context.
    struct SeenDraw {
        const VertexLayout* layout = nullptr;  // Mesh::layout, for the backend's own vertex array.
        unsigned executable = 0;
        unsigned framebuffer = 0;
        unsigned vertices = 0;
        Blend blend;
        std::uint8_t channels = 0;
        Topology topology = Topology::Triangles;
        std::array<std::uint8_t, 5> unused{};

        bool operator==(const SeenDraw&) const = default;
    };

    // A framebuffer of rehearsal.cpp and its pictures.
    struct SmallTarget {
        TargetKind kind;
        unsigned colour = 0;
        unsigned depth = 0;
        unsigned framebuffer = 0;
    };

    // Sets what differs between `wanted` and what the context has.
    void apply(const Output& wanted);
    void apply(const Input& wanted);

    // The parts of apply().
    void apply_draw_state(const DrawState& wanted);
    void apply_stencil(Stencil stencil);
    void apply_program(unsigned program);
    void apply_clip_distances(unsigned wanted);

    // Switches `what` on or off.
    void set_switch(GLenum what, bool on);

    // Makes `vertices`, a vertex array's name or 0 for an empty one, the one in use.
    void bind_vertices(unsigned vertices);

    // Makes input `field` of the vertex array in use read `buffer`.
    void read_field(
        const VertexField& field, unsigned buffer, std::size_t stride, std::size_t start
    );

    // Makes the backend's own vertex array read `mesh`.
    void read_mesh(const Mesh& mesh);

    // Binds `texture` where it can be written, as `target`.
    void edit_texture(GLenum target, unsigned texture);

    // Makes `framebuffer` the one that is read.
    void read_from(unsigned framebuffer);

    // Fills the `pictures` (GL_COLOR_BUFFER_BIT and the like) of what `wanted` draws into.
    void clear_pictures(const Output& wanted, const Clear& values);

    // Returns the context's name of `sampler`, made the first time it is asked for.
    unsigned name_of(const Sampler& sampler);

    // Starts to link `made` from its texts, or takes it from the files of an earlier run.
    void start_link(Executable& made) const;

    // Waits until `made` is linked. False, with the reason in `log`, when it does not build.
    [[nodiscard]] bool finish_link(Executable& made, std::string& log) const;

    // Finds where `made`, a linked program of `info`, has its constants.
    void find_places(const ProgramInfo& info, Executable& made) const;

    // Returns the linked program that draws `info` as its modes are now. With `wait` it is the one
    // with the modes written in, however long that takes to link.
    [[nodiscard]] Executable& drawn_by(ProgramInfo& info, bool wait = false) const;

    // Hands `made` the values of `info` that changed since its last draw.
    void send_values(const ProgramInfo& info, Executable& made) const;

    // Sets the constant at location `at` of the linked `program` to `values`.
    void send(unsigned program, GLint at, const Uniform& uniform, const std::byte* values) const;

    // Gives the values of `program` those of a new one.
    void reset_values(unsigned program);

    // Reads the uniforms of `program` into `info`.
    void read_uniforms(unsigned program, ProgramInfo& info) const;

    // Marks the modes among the uniforms of `info`, which the texts of its stages name.
    static void read_modes(
        ProgramInfo& info, const std::string& vertex, const std::string& fragment
    );

    // Writes `bytes` at `offset` of the program's values.
    void write_values(unsigned program, std::size_t offset, std::span<const std::byte> bytes);

    // Keeps how the draw just made was drawn, for the next runs.
    void note_draw(Topology topology);

    // Draws the program `info`, called `program`, once in the way `way`, into one of `targets`.
    void rehearse(
        unsigned program,
        ProgramInfo& info,
        const DrawnWay& way,
        unsigned zeros,
        std::vector<SmallTarget>& targets
    );

    // Makes the backend's own vertex array read `inputs`, all of them from the start of `buffer`.
    void read_kinds(const InputKinds& inputs, unsigned buffer);

    // Returns a small framebuffer like `kind`, made and added to `targets` if none is there; 0 when
    // the device does not take it.
    unsigned small_target(std::vector<SmallTarget>& targets, const TargetKind& kind);

    // Attaches `texture`, or `surface`, to the framebuffer drawn into.
    void attach(Format format, unsigned texture, unsigned surface);

    Calls m_gl;                              // The context's functions.
    Dialect m_dialect;                       // What kind of context it is.
    Limits m_limits;                         // What limits() gives.
    DeviceInfo m_info;                       // What info() gives.
    Output m_output;                         // Where the draws that follow go.
    Output m_output_set;                     // The same, as the context has it.
    Input m_input;                           // What the draws that follow read.
    Input m_input_set;                       // The same, as the context has it.
    unsigned m_executable = 0;               // The linked program in use.
    unsigned m_clip_distances = 0;           // How many planes are on.
    unsigned m_read = 0;                     // The framebuffer that is read, as the context has it.
    unsigned m_empty = 0;                    // A vertex array without inputs.
    unsigned m_own = 0;                      // The vertex array of record_draws().
    Mesh m_mesh;                             // What it reads.
    std::array<unsigned, 32> m_samplers{};   // name_of()'s.
    ProgramCache m_cache;                    // The programs of earlier runs.
    DrawnBefore m_drawn_before;              // How they were drawn.
    GpuTimer m_timer;                        // Times the sections of a frame.
    bool m_rehearsing = false;               // Whether prepare_draws() draws, not the game.
    int m_prepared = 0;                      // Draws of the prepare_draws() going on so far.
    SeenDraw m_last_draw;                    // The last draw.
    std::unordered_set<std::size_t> m_seen;  // All since the level's load, by their hash.
    std::unordered_map<unsigned, ProgramInfo> m_programs;
    std::unordered_multimap<std::size_t, unsigned> m_parked;  // Those not in use, by their key.
    std::unordered_map<unsigned, Picture> m_textures;
    std::unordered_map<unsigned, Picture> m_surfaces;
    std::unordered_map<unsigned, TargetKind> m_framebuffers;
    std::unordered_map<unsigned, InputKinds> m_inputs;  // Those of each vertex array.
};

}  // namespace openrac::renderer::gpu::opengl
