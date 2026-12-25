// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Builds a program and matches its constants struct with the shader's uniforms (program.h).

#include "polaris/gpu/program.h"

#include <format>
#include <optional>

#include "polaris/gpu/backend.h"

namespace openrac::renderer::gpu {

bool Program::build(const ProgramDesc& desc, std::string& error) {
    m_constants.clear();

    // A shader that does not build says why itself.
    if (!m_shader.build(desc.name, desc.vertex, desc.fragment, error)) {
        return false;
    }

    // Fields that follow each other in both the struct and the block are copied as one.
    for (const Constant& field : desc.constants) {
        const std::optional<std::size_t> to =
            backend().constant_place(id(), field.name, field.size);

        // The struct and the shader disagree: drawing would read the wrong values.
        if (!to) {
            error =
                std::format("{}: no uniform '{}' of {} bytes", desc.name, field.name, field.size);
            release();

            return false;
        }

        ConstantRun* last = m_constants.empty() ? nullptr : &m_constants.back();

        // The field starts where the last run ends, on both sides.
        if (last && last->from + last->size == field.offset && last->to + last->size == *to) {
            last->size += field.size;
        } else {
            m_constants.push_back({field.offset, *to, field.size});
        }
    }

    return true;
}

void Program::release() {
    m_shader.release();
    m_constants.clear();
}

}  // namespace openrac::renderer::gpu
