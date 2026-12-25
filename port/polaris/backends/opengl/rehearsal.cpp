// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Notes the ways that programs are drawn, and draws those of earlier runs ahead, into small
// pictures that nobody sees (drawn_before.h).

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <ranges>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "common/log.h"
#include "polaris/backends/opengl/opengl_backend.h"
#include "polaris/gpu/framebuffer.h"
#include "polaris/gpu/vertex_inputs.h"

namespace openrac::renderer::gpu::opengl {
namespace {

// The width and the height of the pictures.
constexpr int kSide = 4;

// The window's pictures, as far as programs know them.
constexpr TargetKind kWindow{.colour = kind_of(Format::Rgba8)};

}  // namespace

void OpenGlBackend::note_draw(Topology topology) {
    const SeenDraw draw{
        .layout = m_input_set.vertices == m_own ? m_mesh.layout : nullptr,
        .executable = m_executable,
        .framebuffer = m_output_set.framebuffer,
        .vertices = m_input_set.vertices,
        .blend = m_output_set.draw.blend,
        .channels = m_output_set.draw.channels,
        .topology = topology,
    };

    static_assert(std::has_unique_object_representations_v<SeenDraw>, "its bytes are hashed");

    // Most draws are like the last one.
    if (draw == m_last_draw || m_rehearsing || !m_drawn_before.enabled()) {
        return;
    }

    m_last_draw = draw;

    const std::string_view bytes(reinterpret_cast<const char*>(&draw), sizeof(draw));

    // The level was drawn like this before.
    if (!m_seen.insert(std::hash<std::string_view>{}(bytes)).second) {
        return;
    }

    const auto program = m_programs.find(m_input_set.program);
    const auto target = m_framebuffers.find(draw.framebuffer);
    const auto inputs = m_inputs.find(draw.vertices);

    // Nothing was drawn, or a way has no room for all its modes.
    if (program == m_programs.end() || program->second.modes.size() > DrawnWay{}.modes.size()) {
        return;
    }

    DrawnWay way{
        .program = program->second.key,
        .kind = {
            .target = target != m_framebuffers.end() ? target->second : kWindow,
            .blend = draw.blend,
            .channels = draw.channels,
            .topology = topology,
            .inputs = inputs != m_inputs.end() ? inputs->second : InputKinds{},
        },
    };

    std::ranges::copy(program->second.modes, way.modes.begin());
    m_drawn_before.note(way);
}

float OpenGlBackend::prepare_draws(double seconds, Prepare /*wanted*/) {
    const auto started = std::chrono::steady_clock::now();
    // The next draw needs none of what is set here.
    const Output output = std::exchange(m_output, {});
    const Input input = std::exchange(m_input, {});

    constexpr std::array<std::byte, 64> kZeros{};
    const unsigned zeros = make_buffer();

    std::vector<SmallTarget> targets;
    std::size_t left = 0;
    int drawn = 0;

    write_buffer(zeros, kZeros.data(), kZeros.size(), Usage::Static);
    m_rehearsing = true;

    // Those of the programs that the level has, once in a run.
    for (DrawnWay& way : m_drawn_before.ways()) {
        const auto program = std::ranges::find_if(m_programs, [&way](const auto& held) {
            return held.second.key == way.program;
        });

        // A later level may have it.
        if (way.prepared != 0 || program == m_programs.end()) {
            continue;
        }

        // The time is up, once one of them is drawn: the next call goes on.
        if (drawn > 0
            && std::chrono::steady_clock::now() - started
                   >= std::chrono::duration<double>(seconds)) {
            ++left;
            continue;
        }

        way.prepared = 1;
        rehearse(program->first, program->second, way, zeros, targets);
        ++drawn;
    }

    // The next level may need other ones.
    for (const SmallTarget& target : targets) {
        free_framebuffer(target.framebuffer);
        free_surface(target.colour);
        free_surface(target.depth);
    }

    free_buffer(zeros);
    m_rehearsing = false;
    m_mesh = {};
    m_output = output;
    m_input = input;
    // Names of the last level may mean something else now.
    m_seen.clear();
    m_last_draw = {};
    m_prepared += drawn;

    // More to do in the next call.
    if (left != 0) {
        return static_cast<float>(m_prepared)
               / static_cast<float>(static_cast<std::size_t>(m_prepared) + left);
    }

    m_drawn_before.save();
    log::info("{} draws of earlier runs prepared", std::exchange(m_prepared, 0));

    return 1.0f;
}

void OpenGlBackend::rehearse(
    unsigned program,
    ProgramInfo& info,
    const DrawnWay& way,
    unsigned zeros,
    std::vector<SmallTarget>& targets
) {
    const unsigned framebuffer = small_target(targets, way.kind.target);

    // The device takes it no more.
    if (framebuffer == 0) {
        return;
    }

    const std::vector<std::byte> values = info.values;
    std::size_t mode = 0;

    // The modes are in the uniforms' order.
    for (const Uniform& uniform : info.uniforms) {
        // The others change nothing for the driver.
        if (uniform.is_mode && mode < way.modes.size()) {
            write_values(program, uniform.offset, std::as_bytes(std::span(&way.modes[mode++], 1)));
        }
    }

    // draw_vertices() asks for it again, but would not wait.
    static_cast<void>(drawn_by(info, true));

    m_output = {
        .framebuffer = framebuffer,
        .area = {0, 0, kSide, kSide},
        .draw = {.blend = way.kind.blend, .channels = way.kind.channels},
    };
    m_input = {.program = program, .vertices = m_own};
    read_kinds(way.kind.inputs, zeros);
    draw_vertices(way.kind.topology, 0, 3, 1);
    write_values(program, 0, values);
}

void OpenGlBackend::read_kinds(const InputKinds& inputs, unsigned buffer) {
    std::array<std::vector<VertexField>, 2> fields;

    // Those of a vertex, and those of an instance.
    for (unsigned input = 0; input < inputs.size(); ++input) {
        const unsigned kind = inputs[input];

        // It is off.
        if (kind == 0) {
            continue;
        }

        fields[(kind & kPerInstance) != 0 ? 1 : 0].push_back(
            {.location = input, .format = static_cast<VertexFormat>((kind & ~kPerInstance) - 1)}
        );
    }

    const std::array<VertexStream, 2> streams{
        VertexStream{.buffer = buffer, .layout = {.fields = fields[0]}},
        VertexStream{.buffer = buffer, .layout = {.fields = fields[1]}, .per_instance = true},
    };

    write_inputs(m_own, streams, 0);
}

unsigned OpenGlBackend::small_target(std::vector<SmallTarget>& targets, const TargetKind& kind) {
    // An earlier way may have needed it.
    if (const auto held = std::ranges::find(targets, kind, &SmallTarget::kind);
        held != targets.end()) {
        return held->framebuffer;
    }

    const auto surface = [&](std::uint8_t format) {
        // 0 is none.
        return format != 0
                   ? make_surface(static_cast<Format>(format - 1), kSide, kSide, kind.samples)
                   : 0;
    };

    SmallTarget made{.kind = kind, .colour = surface(kind.colour), .depth = surface(kind.depth)};

    made.framebuffer =
        make_framebuffer({.colour_surface = made.colour, .depth_surface = made.depth});
    targets.push_back(made);

    return made.framebuffer;
}

}  // namespace openrac::renderer::gpu::opengl
