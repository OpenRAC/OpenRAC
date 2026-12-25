// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The calls that record() callbacks draw with (target.h, draw_state.h, slots.h, vertex_inputs.h and
// submit.h), counted and handed to the backend.

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>

#include "polaris/core/renderer.h"
#include "polaris/gpu/backend.h"
#include "polaris/gpu/draw_state.h"
#include "polaris/gpu/rect.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/stats.h"
#include "polaris/gpu/submit.h"
#include "polaris/gpu/target.h"
#include "polaris/gpu/vertex_inputs.h"

namespace openrac::renderer::gpu {

// ---- The target ----

void set_target(const RenderTarget& target) {
    set_target(target.framebuffer, {.width = target.width, .height = target.height});
}

void set_target(unsigned framebuffer, const Rect& area) {
    set_framebuffer(framebuffer);
    set_area(area);
    keep_inside(std::nullopt);
}

void set_framebuffer(unsigned framebuffer) {
    stats::count_target();
    backend().set_framebuffer(framebuffer);
}

void set_area(const Rect& area) {
    backend().set_area(area);
}

void keep_inside(const std::optional<Rect>& area) {
    backend().keep_inside(area);
}

unsigned target_framebuffer() {
    return backend().target_framebuffer();
}

Rect target_area() {
    return backend().target_area();
}

int samples_of(unsigned framebuffer) {
    return backend().samples_of(framebuffer);
}

void attach_depth(unsigned framebuffer, unsigned texture) {
    backend().attach_depth(framebuffer, texture);
}

void clear(const Clear& values) {
    backend().clear(values);
}

void drop(unsigned framebuffer, std::uint8_t pictures) {
    backend().drop(framebuffer, pictures);
}

void copy(const Copy& what) {
    backend().copy(what);
}

// ---- How and what draws read ----

void set_draw_state(const DrawState& state) {
    backend().set_draw_state(state);
}

void set_depth_clamp(bool on) {
    backend().set_depth_clamp(on);
}

void set_precise_depth(bool on) {
    backend().set_precise_depth(on);
}

void set_wireframe(bool on) {
    backend().set_wireframe(on);
}

void use_texture(unsigned slot, unsigned texture) {
    backend().use_texture(slot, texture);
}

void use_texels(unsigned slot, unsigned records) {
    backend().use_texels(slot, records);
}

void use_storage(unsigned slot, unsigned buffer) {
    backend().use_storage(slot, buffer);
}

VertexInputs::VertexInputs(VertexInputs&& other) noexcept : m_id(std::exchange(other.m_id, 0)) {}

VertexInputs& VertexInputs::operator=(VertexInputs&& other) noexcept {
    m_id = std::exchange(other.m_id, 0);

    return *this;
}

void VertexInputs::make(std::span<const VertexStream> streams, unsigned indices) {
    // The first call makes it.
    if (m_id == 0) {
        m_id = backend().make_inputs();
    }

    backend().write_inputs(m_id, streams, indices);
}

void VertexInputs::release() {
    // Nothing was made before the first make().
    if (m_id != 0) {
        backend().free_inputs(m_id);
    }

    m_id = 0;
}

void use_inputs(unsigned inputs) {
    backend().use_inputs(inputs);
}

void use_indices(unsigned indices) {
    backend().use_indices(indices);
}

// ---- The draws ----

std::uint64_t triangles_of(Topology topology, unsigned count) {
    // Each shape needs its own number of vertices.
    switch (topology) {
        case Topology::Triangles:
            return count / 3;
        case Topology::TriangleStrip:
            return std::max(count, 2u) - 2;
        case Topology::Lines:
            break;
    }

    return 0;
}

void draw_vertices(Topology topology, unsigned first, unsigned count, unsigned instances) {
    stats::count_draw(triangles_of(topology, count) * instances);
    backend().draw_vertices(topology, first, count, instances);
}

void draw_screen() {
    // The shader reads no buffer.
    use_inputs(0);
    draw_vertices(Topology::Triangles, 0, 3);
}

void draw_indices(unsigned first, unsigned count, IndexType type, unsigned instances) {
    stats::count_draw(triangles_of(Topology::Triangles, count) * instances);
    backend().draw_indices(first, count, type, instances);
}

void dispatch(unsigned x, unsigned y, unsigned z) {
    backend().dispatch(x, y, z);
}

void finish_writes() {
    backend().finish_writes();
}

void prepare_enhanced(bool on) {
    backend().prepare_enhanced(on);
}

float prepare_draws(double seconds, Prepare wanted) {
    return backend().prepare_draws(seconds, wanted);
}

bool wants_programs() {
    return backend().wants_programs();
}

void programs_made() {
    backend().programs_made();
}

}  // namespace openrac::renderer::gpu
