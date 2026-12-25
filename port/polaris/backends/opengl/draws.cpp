// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Draws and clears with OpenGL (opengl_backend.h). What the renderers set is only noted; a draw
// tells the context what changed since the last one (state.h).

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>

#include "polaris/backends/opengl/opengl_backend.h"
#include "polaris/gpu/submit.h"
#include "polaris/gpu/target.h"
#include "polaris/gpu/vertex_inputs.h"

namespace openrac::renderer::gpu::opengl {
namespace {

// Returns OpenGL's number for `factor`.
GLenum number_of(Factor factor) {
    // Every factor has one.
    switch (factor) {
        case Factor::Zero:
            return GL_ZERO;
        case Factor::One:
            return GL_ONE;
        case Factor::SourceColour:
            return GL_SRC_COLOR;
        case Factor::SourceAlpha:
            return GL_SRC_ALPHA;
        case Factor::OneMinusSourceAlpha:
            return GL_ONE_MINUS_SRC_ALPHA;
        case Factor::TargetColour:
            return GL_DST_COLOR;
        case Factor::TargetAlpha:
            return GL_DST_ALPHA;
        case Factor::OneMinusTargetAlpha:
            return GL_ONE_MINUS_DST_ALPHA;
        case Factor::ConstantColour:
            return GL_CONSTANT_COLOR;
        case Factor::ConstantAlpha:
            return GL_CONSTANT_ALPHA;
        case Factor::OneMinusConstantAlpha:
            return GL_ONE_MINUS_CONSTANT_ALPHA;
    }

    return GL_ONE;
}

// Returns OpenGL's number for `op`.
GLenum number_of(BlendOp op) {
    // Every way to put two colours together has one.
    switch (op) {
        case BlendOp::Add:
            return GL_FUNC_ADD;
        case BlendOp::TargetMinusSource:
            return GL_FUNC_REVERSE_SUBTRACT;
        case BlendOp::SourceMinusTarget:
            return GL_FUNC_SUBTRACT;
    }

    return GL_FUNC_ADD;
}

// Returns OpenGL's number for `compare`.
GLenum number_of(Compare compare) {
    // Every comparison has one.
    switch (compare) {
        case Compare::Always:
            return GL_ALWAYS;
        case Compare::Never:
            return GL_NEVER;
        case Compare::Less:
            return GL_LESS;
        case Compare::Equal:
            return GL_EQUAL;
        case Compare::GreaterEqual:
            return GL_GEQUAL;
        case Compare::Greater:
            return GL_GREATER;
    }

    return GL_ALWAYS;
}

// Returns OpenGL's number for `topology`.
GLenum number_of(Topology topology) {
    // Every shape has one.
    switch (topology) {
        case Topology::Triangles:
            return GL_TRIANGLES;
        case Topology::TriangleStrip:
            return GL_TRIANGLE_STRIP;
        case Topology::Lines:
            return GL_LINES;
    }

    return GL_TRIANGLES;
}

// Returns OpenGL's number for `type`.
GLenum number_of(IndexType type) {
    return type == IndexType::Bits32 ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT;
}

// Returns where index `first` is in its buffer, as OpenGL's draws take it.
const void* index_place(unsigned first, IndexType type) {
    const std::uintptr_t offset =
        static_cast<std::uintptr_t>(first) * (type == IndexType::Bits32 ? 4 : 2);

    // NOLINTNEXTLINE(performance-no-int-to-ptr): an offset, in the parameter that held a pointer once
    return reinterpret_cast<const void*>(offset);
}

// What OpenGL needs to know of a vertex field.
struct FieldType {
    GLint size = 4;             // How many numbers it has.
    GLenum type = GL_FLOAT;     // What each is.
    bool whole = false;         // The shader reads whole numbers.
    GLboolean unit = GL_FALSE;  // Whole numbers are read as 0 to 1.
};

// Returns it for `format`.
FieldType type_of(VertexFormat format) {
    // Every format has one.
    switch (format) {
        case VertexFormat::Float1:
            return {.size = 1};
        case VertexFormat::Float2:
            return {.size = 2};
        case VertexFormat::Float3:
            return {.size = 3};
        case VertexFormat::Float4:
            return {};
        case VertexFormat::Half4:
            return {.type = GL_HALF_FLOAT};
        case VertexFormat::UnitByte1:
            return {.size = 1, .type = GL_UNSIGNED_BYTE, .unit = GL_TRUE};
        case VertexFormat::UnitByte4:
            return {.type = GL_UNSIGNED_BYTE, .unit = GL_TRUE};
        case VertexFormat::Byte4:
            return {.type = GL_UNSIGNED_BYTE, .whole = true};
        case VertexFormat::Whole3:
            return {.size = 3, .type = GL_UNSIGNED_INT, .whole = true};
    }

    return {};
}

}  // namespace

// ---- Telling the context what changed ----

void OpenGlBackend::set_switch(GLenum what, bool on) {
    // OpenGL has a call for each way.
    if (on) {
        m_gl.Enable(what);
    } else {
        m_gl.Disable(what);
    }
}

void OpenGlBackend::apply_draw_state(const DrawState& wanted) {
    const DrawState& had = m_output_set.draw;

    // The colours drawn are mixed with the target's, or replace them.
    if (wanted.blend != had.blend) {
        const Blend& blend = wanted.blend;

        set_switch(GL_BLEND, blend != kReplace);
        m_gl.BlendFuncSeparate(
            number_of(blend.source),
            number_of(blend.target),
            number_of(blend.source_alpha),
            number_of(blend.target_alpha)
        );
        m_gl.BlendEquation(number_of(blend.op));
    }

    // Few draws use it.
    if (wanted.blend_constant != had.blend_constant) {
        const auto& [r, g, b, a] = wanted.blend_constant;

        m_gl.BlendColor(r, g, b, a);
    }

    // Each channel has a mask of its own.
    if (wanted.channels != had.channels) {
        m_gl.ColorMask(
            (wanted.channels & kRed) != 0,
            (wanted.channels & kGreen) != 0,
            (wanted.channels & kBlue) != 0,
            (wanted.channels & kAlpha) != 0
        );
    }

    // The context writes depth only while it tests it.
    if (wanted.depth != had.depth || wanted.depth_write != had.depth_write) {
        set_switch(GL_DEPTH_TEST, wanted.depth != Compare::Always || wanted.depth_write);
        m_gl.DepthFunc(number_of(wanted.depth));
        m_gl.DepthMask(wanted.depth_write);
    }

    // The front is where corners run counterclockwise, as a context starts.
    if (wanted.cull != had.cull) {
        set_switch(GL_CULL_FACE, wanted.cull != Cull::None);
        m_gl.CullFace(wanted.cull == Cull::Front ? GL_FRONT : GL_BACK);
    }
}

void OpenGlBackend::apply_stencil(Stencil stencil) {
    set_switch(GL_STENCIL_TEST, stencil != Stencil::Unused);

    // A count changes it, a test only reads it.
    switch (stencil) {
        case Stencil::Unused:
            // Clears write it all.
            m_gl.StencilMask(~0u);
            break;
        case Stencil::CountVolumes:
            m_gl.StencilMask(~0u);
            m_gl.StencilFunc(GL_ALWAYS, 0, ~0u);
            m_gl.StencilOpSeparate(GL_BACK, GL_KEEP, GL_INCR_WRAP, GL_KEEP);
            m_gl.StencilOpSeparate(GL_FRONT, GL_KEEP, GL_DECR_WRAP, GL_KEEP);
            break;
        case Stencil::WhereCounted:
            m_gl.StencilMask(0);
            m_gl.StencilFunc(GL_NOTEQUAL, 0, ~0u);
            break;
    }
}

void OpenGlBackend::apply(const Output& wanted) {
    // Most draws go where the last one went.
    if (wanted == m_output_set) {
        return;
    }

    // Another framebuffer, 0 for the window.
    if (wanted.framebuffer != m_output_set.framebuffer) {
        m_gl.BindFramebuffer(GL_DRAW_FRAMEBUFFER, wanted.framebuffer);
    }

    // Another part of it.
    if (wanted.area != m_output_set.area) {
        const Rect& area = wanted.area;

        m_gl.Viewport(area.x, area.y, area.width, area.height);
    }

    // Another part to keep inside.
    if (wanted.inside != m_output_set.inside) {
        set_switch(GL_SCISSOR_TEST, wanted.inside.has_value());

        // Without one the last part does not matter.
        if (wanted.inside) {
            const Rect& area = *wanted.inside;

            m_gl.Scissor(area.x, area.y, area.width, area.height);
        }
    }

    apply_draw_state(wanted.draw);

    // Only volume shadows count in the stencil.
    if (wanted.stencil != m_output_set.stencil) {
        apply_stencil(wanted.stencil);
    }

    // The renderers ask for it only where limits() has it.
    if (wanted.depth_clamp != m_output_set.depth_clamp && m_limits.depth_clamp) {
        set_switch(GL_DEPTH_CLAMP, wanted.depth_clamp);
    }

    // The same.
    if (wanted.precise_depth != m_output_set.precise_depth && m_limits.precise_depth) {
        m_gl.ClipControl(
            GL_LOWER_LEFT, wanted.precise_depth ? GL_ZERO_TO_ONE : GL_NEGATIVE_ONE_TO_ONE
        );
    }

    // OpenGL ES mostly fills its triangles.
    if (wanted.wireframe != m_output_set.wireframe && m_gl.PolygonMode != nullptr) {
        m_gl.PolygonMode(GL_FRONT_AND_BACK, wanted.wireframe ? GL_LINE : GL_FILL);
    }

    m_output_set = wanted;
}

void OpenGlBackend::apply_program(unsigned program) {
    const auto found = m_programs.find(program);

    m_input_set.program = program;

    // Nothing was built.
    if (found == m_programs.end()) {
        return;
    }

    Executable& drawn = drawn_by(found->second);

    // Draws that follow each other often share it.
    if (drawn.name != m_executable) {
        m_gl.UseProgram(drawn.name);
        m_executable = drawn.name;
        apply_clip_distances(found->second.clip_distances);
    }

    send_values(found->second, drawn);
}

void OpenGlBackend::apply_clip_distances(unsigned wanted) {
    // A plane that is on must be written by the shader, and one that is off cuts nothing.
    for (unsigned plane = std::min(m_clip_distances, wanted);
         plane < std::max(m_clip_distances, wanted);
         ++plane) {
        // OpenGL ES may not have them (stage_text()).
        if (m_dialect.clip_distance) {
            set_switch(GL_CLIP_DISTANCE0 + plane, plane < wanted);
        }
    }

    m_clip_distances = wanted;
}

void OpenGlBackend::bind_vertices(unsigned vertices) {
    // They mostly are in use already.
    if (vertices != m_input_set.vertices) {
        m_gl.BindVertexArray(vertices != 0 ? vertices : m_empty);
        m_input_set.vertices = vertices;
    }
}

void OpenGlBackend::apply(const Input& wanted) {
    apply_program(wanted.program);
    bind_vertices(wanted.vertices);

    // The places that changed.
    for (unsigned slot = 0; slot < wanted.textures.size(); ++slot) {
        // Most have not.
        if (wanted.textures[slot] != m_input_set.textures[slot]) {
            m_gl.ActiveTexture(GL_TEXTURE0 + slot);
            m_gl.BindTexture(
                slot < kTextureSlots ? GL_TEXTURE_2D : GL_TEXTURE_BUFFER, wanted.textures[slot]
            );
            m_input_set.textures[slot] = wanted.textures[slot];
        }
    }

    // The same for how they are read.
    for (unsigned slot = 0; slot < wanted.samplers.size(); ++slot) {
        // Most are read their textures' own way.
        if (wanted.samplers[slot] != m_input_set.samplers[slot]) {
            m_gl.BindSampler(slot, wanted.samplers[slot]);
            m_input_set.samplers[slot] = wanted.samplers[slot];
        }
    }
}

// ---- The target ----

void OpenGlBackend::set_framebuffer(unsigned framebuffer) {
    m_output.framebuffer = framebuffer;
}

void OpenGlBackend::set_area(const Rect& area) {
    m_output.area = area;
}

void OpenGlBackend::keep_inside(const std::optional<Rect>& area) {
    m_output.inside = area;
}

unsigned OpenGlBackend::target_framebuffer() const {
    return m_output.framebuffer;
}

Rect OpenGlBackend::target_area() const {
    return m_output.area;
}

void OpenGlBackend::clear_pictures(const Output& wanted, const Clear& values) {
    Output output = wanted;
    GLbitfield pictures = 0;

    // Every channel and the depth are written, whatever the draws do.
    output.draw.channels = kAllChannels;
    output.draw.depth_write = true;
    output.stencil = Stencil::Unused;
    apply(output);

    // The colour.
    if (values.colour) {
        const auto& [r, g, b, a] = *values.colour;

        m_gl.ClearColor(r, g, b, a);
        pictures |= GL_COLOR_BUFFER_BIT;
    }

    // The depth.
    if (values.depth) {
        m_gl.ClearDepthf(*values.depth);
        pictures |= GL_DEPTH_BUFFER_BIT;
    }

    // The stencil, to 0 as a context starts.
    if (values.stencil) {
        pictures |= GL_STENCIL_BUFFER_BIT;
    }

    m_gl.Clear(pictures);
}

void OpenGlBackend::clear(const Clear& values) {
    clear_pictures(m_output, values);
}

void OpenGlBackend::clear_stencil(unsigned framebuffer, const Rect& area) {
    clear_pictures({.framebuffer = framebuffer, .inside = area}, {.stencil = true});
}

void OpenGlBackend::clear_whole(
    unsigned framebuffer, const std::array<float, 4>& colour, std::optional<float> depth
) {
    clear_pictures({.framebuffer = framebuffer}, {.colour = colour, .depth = depth});
}

// ---- How and what draws read ----

void OpenGlBackend::set_draw_state(const DrawState& state) {
    m_output.draw = state;
}

void OpenGlBackend::set_depth_clamp(bool on) {
    m_output.depth_clamp = on;
}

void OpenGlBackend::set_precise_depth(bool on) {
    m_output.precise_depth = on;
}

void OpenGlBackend::set_wireframe(bool on) {
    m_output.wireframe = on;
}

void OpenGlBackend::use_program(unsigned program) {
    m_input.program = program;
}

void OpenGlBackend::use_texture(unsigned slot, unsigned texture) {
    m_input.textures[slot] = texture;
}

void OpenGlBackend::use_texels(unsigned slot, unsigned records) {
    // The places past these are read by Enhanced rendering alone.
    if (slot < kTexelSlots) {
        m_input.textures[kTextureSlots + slot] = records;
    }
}

void OpenGlBackend::use_storage(unsigned, unsigned) {
    throw std::logic_error("OpenGL draws without storage buffers");
}

// ---- Vertices ----

void OpenGlBackend::read_field(
    const VertexField& field, unsigned buffer, std::size_t stride, std::size_t start
) {
    const FieldType type = type_of(field.format);

    // NOLINTNEXTLINE(performance-no-int-to-ptr): an offset, in the parameter that held a pointer once
    const auto* const place = reinterpret_cast<const void*>(start + field.offset);

    m_gl.BindBuffer(GL_ARRAY_BUFFER, buffer);

    // Whole numbers have a call of their own.
    if (type.whole) {
        m_gl.VertexAttribIPointer(
            field.location, type.size, type.type, static_cast<GLsizei>(stride), place
        );
    } else {
        m_gl.VertexAttribPointer(
            field.location, type.size, type.type, type.unit, static_cast<GLsizei>(stride), place
        );
    }
}

unsigned OpenGlBackend::make_inputs() {
    GLuint inputs = 0;

    m_gl.GenVertexArrays(1, &inputs);
    m_inputs[inputs] = {};

    return inputs;
}

void OpenGlBackend::write_inputs(
    unsigned inputs, std::span<const VertexStream> streams, unsigned indices
) {
    InputKinds& held = m_inputs.at(inputs);
    InputKinds wanted{};

    bind_vertices(inputs);

    // Each buffer brings some of the shader's inputs.
    for (const VertexStream& stream : streams) {
        // Each field goes to its place in the shader.
        for (const VertexField& field : stream.layout.fields) {
            read_field(field, stream.buffer, stream.layout.stride, stream.start);
            m_gl.VertexAttribDivisor(field.location, stream.per_instance ? 1 : 0);
            wanted[field.location] = kind_of(field.format, stream.per_instance);
        }
    }

    // The inputs that go on or off.
    for (unsigned input = 0; input < wanted.size(); ++input) {
        // OpenGL has a call for each way.
        if (wanted[input] != 0 && held[input] == 0) {
            m_gl.EnableVertexAttribArray(input);
        } else if (wanted[input] == 0 && held[input] != 0) {
            m_gl.DisableVertexAttribArray(input);
        }
    }

    held = wanted;
    m_gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
}

void OpenGlBackend::free_inputs(unsigned inputs) {
    m_gl.DeleteVertexArrays(1, &inputs);
    m_inputs.erase(inputs);

    // The draws that follow read none.
    if (m_input.vertices == inputs) {
        m_input.vertices = 0;
    }

    // The context is left without one, which is no array at all.
    if (m_input_set.vertices == inputs) {
        m_input_set.vertices = 0;
        m_gl.BindVertexArray(m_empty);
    }
}

void OpenGlBackend::use_inputs(unsigned inputs) {
    m_input.vertices = inputs;
}

void OpenGlBackend::use_indices(unsigned indices) {
    bind_vertices(m_input.vertices);
    m_gl.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
}

void OpenGlBackend::read_mesh(const Mesh& mesh) {
    // Draws that follow each other mostly read the same buffers.
    if (mesh == m_mesh) {
        return;
    }

    const VertexStream stream{
        .buffer = mesh.vertices, .layout = mesh.layout != nullptr ? *mesh.layout : VertexLayout{}
    };

    write_inputs(m_own, std::span(&stream, 1), mesh.indices);
    m_mesh = mesh;
}

// ---- The draws ----

void OpenGlBackend::draw_vertices(
    Topology topology, unsigned first, unsigned count, unsigned instances
) {
    apply(m_output);
    apply(m_input);
    m_gl.DrawArraysInstanced(
        number_of(topology),
        static_cast<GLint>(first),
        static_cast<GLsizei>(count),
        static_cast<GLsizei>(instances)
    );
    note_draw(topology);
}

void OpenGlBackend::draw_indices(
    unsigned first, unsigned count, IndexType type, unsigned instances
) {
    apply(m_output);
    apply(m_input);
    m_gl.DrawElementsInstanced(
        GL_TRIANGLES,
        static_cast<GLsizei>(count),
        number_of(type),
        index_place(first, type),
        static_cast<GLsizei>(instances)
    );
    note_draw(Topology::Triangles);
}

void OpenGlBackend::record_draws(
    unsigned framebuffer, const Rect& area, std::span<const Draw> draws
) {
    // Each draw says all it needs.
    for (const Draw& draw : draws) {
        const Geometry& geometry = draw.geometry;
        const unsigned program = draw.program->id();
        // The places that the draw does not name keep what they have.
        Input input = m_input_set;

        read_mesh(
            {.layout = geometry.layout,
             .vertices = geometry.vertices != nullptr ? geometry.vertices->id() : 0,
             .indices = geometry.indices != nullptr ? geometry.indices->id() : 0}
        );
        input.program = program;
        input.vertices = m_own;
        std::ranges::copy(draw.textures, input.textures.begin());

        // A texture without a sampler is read its own way.
        for (std::size_t slot = 0; slot < draw.textures.size(); ++slot) {
            input.samplers[slot] = slot < draw.samplers.size() ? name_of(draw.samplers[slot]) : 0;
        }

        apply(
            Output{
                .framebuffer = framebuffer,
                .area = area,
                .inside = draw.scissor,
                .draw =
                    {.blend = draw.blend,
                     .blend_constant = {0.0f, 0.0f, 0.0f, draw.blend_constant},
                     .channels = draw.channels,
                     .depth = draw.depth,
                     .depth_write = draw.depth_write},
                .stencil = draw.stencil,
            }
        );

        // The constants of this draw.
        for (const ConstantRun& run : draw.program->constants()) {
            write_values(program, run.to, draw.constants.subspan(run.from, run.size));
        }

        apply(input);

        const GLenum shape = number_of(draw.topology);
        const auto count = static_cast<GLsizei>(draw.count);

        // Without indices the vertices are drawn in their own order.
        if (geometry.indices != nullptr) {
            m_gl.DrawElementsBaseVertex(
                shape,
                count,
                number_of(geometry.index_type),
                index_place(draw.first, geometry.index_type),
                draw.base_vertex
            );
        } else {
            m_gl.DrawArraysInstanced(shape, static_cast<GLint>(draw.first), count, 1);
        }

        note_draw(draw.topology);
    }
}

void OpenGlBackend::dispatch(unsigned, unsigned, unsigned) {
    throw std::logic_error("OpenGL draws without compute programs");
}

void OpenGlBackend::finish_writes() {
    // No program writes a buffer.
}

}  // namespace openrac::renderer::gpu::opengl
