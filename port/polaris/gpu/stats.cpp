// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The counts of stats.h and the lists behind them.

#include "polaris/gpu/stats.h"

#include <algorithm>
#include <map>
#include <unordered_map>
#include <utility>

#include "common/stats.h"

namespace openrac::renderer::gpu::stats {

namespace {

using openrac::stats::count;
using openrac::stats::Counter;

// The most failures kept; the oldest goes first.
constexpr std::size_t kMaxFailures = 32;

// Everything this file keeps.
struct State {
    std::unordered_map<unsigned, std::uint64_t> textures;  // Their bytes, by id.
    std::uint64_t texture_bytes = 0;
    std::map<unsigned, Program> programs;
    unsigned program = 0;  // The one in use.
    std::vector<std::string> failures;
};

// Returns the one State, made on first use.
State& state() {
    static State s;

    return s;
}

// Returns the path of the built-in file whose text is `source`; empty when there is none.
std::string file_of(std::string_view source) {
    const auto& files = openrac::stats::embedded_shaders();

    const auto found = std::ranges::find_if(files, [source](const openrac::stats::ShaderFile& f) {
        return source == f.text;
    });

    return found != files.end() ? found->path : "";
}

}  // namespace

Textures textures() {
    return {state().textures.size(), state().texture_bytes};
}

std::vector<Program> programs() {
    std::vector<Program> list;

    // The map is in the order of the ids.
    for (const auto& [id, program] : state().programs) {
        list.push_back(program);
    }

    return list;
}

void reset_binds() {
    // binds_total keeps counting.
    for (auto& [id, program] : state().programs) {
        program.binds = 0;
    }
}

const std::vector<std::string>& failures() {
    return state().failures;
}

void size_texture(unsigned texture, std::uint64_t bytes) {
    State& s = state();

    const auto [found, added] = s.textures.try_emplace(texture, 0);

    s.texture_bytes += bytes - found->second;
    found->second = bytes;

    // Nothing is left of it.
    if (bytes == 0) {
        s.textures.erase(found);
    }
}

void count_upload(std::uint64_t bytes) {
    count(Counter::TextureUploads);
    count(Counter::TextureUploadBytes, bytes);
}

void count_buffer_upload(std::uint64_t bytes) {
    count(Counter::BufferUploadBytes, bytes);
}

void add_program(
    unsigned program, std::string_view name, std::string_view vertex, std::string_view fragment
) {
    state().programs[program] = {
        .id = program,
        .name = std::string(name),
        .vertex_file = file_of(vertex),
        .fragment_file = file_of(fragment),
    };
}

void remove_program(unsigned program) {
    State& s = state();

    s.programs.erase(program);

    // The id may name another program later, whose first use counts.
    if (s.program == program) {
        s.program = 0;
    }
}

void add_failure(std::string text) {
    State& s = state();

    // The oldest makes room.
    if (s.failures.size() >= kMaxFailures) {
        s.failures.erase(s.failures.begin());
    }

    s.failures.push_back(std::move(text));
}

void count_bind(unsigned program) {
    State& s = state();

    // The program in use stays.
    if (program == s.program) {
        return;
    }

    s.program = program;
    count(Counter::ProgramBinds);

    // Program 0 is not listed.
    if (const auto found = s.programs.find(program); found != s.programs.end()) {
        ++found->second.binds;
        ++found->second.binds_total;
    }
}

void count_target() {
    count(Counter::FramebufferBinds);
}

void count_draw(std::uint64_t triangles) {
    count(Counter::DrawCalls);
    count(Counter::Triangles, triangles);
}

}  // namespace openrac::renderer::gpu::stats
