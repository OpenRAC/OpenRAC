// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A bucket renderer for tests that reads back the world prepass's attachments.

#pragma once

#include <utility>

#include "polaris/core/framebuffer.h"
#include "polaris/core/renderer.h"
#include "polaris/core/shader.h"
#include "tests/check.h"
#include "tests/gl_calls/gl_calls.h"
#include "tests/graph_fixture.h"

namespace openrac::test {
// Observe the real prepass without changing its geometry, then read its completed attachments.
class PrepassCapture final : public renderer::BucketRenderer {
public:
    // Makes the capture in the particle bucket.
    PrepassCapture() : BucketRenderer("prepass comparison", renderer::Bucket::Particles) {}

    bool init(renderer::RenderState&, std::string& error) override {
        gl::glGenVertexArrays(1, &m_vao);
        return m_shader.build(
            "prepass attachment readback",
            R"(#version 430 core
void main(){vec2 p=vec2(float((gl_VertexID<<1)&2),float(gl_VertexID&2));gl_Position=vec4(p*2.-1.,0,1);})",
            R"(#version 430 core
uniform sampler2D tex_T0;
layout(location=0) out vec4 result;
void main(){uint b=floatBitsToUint(texelFetch(tex_T0,ivec2(gl_FragCoord.xy),0).r);
result=vec4(float(b&255u),float((b>>8)&255u),float((b>>16)&255u),float(b>>24))/255.;})",
            error
        );
    }

    void render_depth(const renderer::FrameInput&, renderer::RenderState& state) override {
        m_normal = state.target.normal_texture;
        m_depth = state.target.depth_texture;
    }

    void render(const renderer::FrameInput&, renderer::RenderState&) override {}

    // The before-particles hook runs outside the world pass and before depth is discarded.
    void capture(const renderer::RenderTarget& target) {
        // Resize the output to the target.
        if (m_output.width() != target.width || m_output.height() != target.height) {
            std::string error;

            CHECK(m_output.create(target.width, target.height, error));
        }

        const auto read_depth = [&](unsigned texture) {
            // Without a texture there is nothing to read.
            if (!texture) {
                return std::vector<std::uint8_t>{};
            }

            gl::glBindFramebuffer(gl::GL_FRAMEBUFFER, m_output.id());
            gl::glViewport(0, 0, target.width, target.height);
            gl::glDisable(gl::GL_DEPTH_TEST);
            gl::glDisable(gl::GL_STENCIL_TEST);
            gl::glDisable(gl::GL_BLEND);
            gl::glDisable(gl::GL_CULL_FACE);
            gl::glDisable(gl::GL_SCISSOR_TEST);
            gl::glColorMask(gl::GL_TRUE, gl::GL_TRUE, gl::GL_TRUE, gl::GL_TRUE);
            m_shader.use();
            gl::glUniform1i(m_shader.uniform("tex_T0"), 0);
            gl::glActiveTexture(gl::GL_TEXTURE0);
            gl::glBindTexture(gl::GL_TEXTURE_2D, texture);
            gl::glBindVertexArray(m_vao);
            openrac::test::graph_draw(gl::glDrawArrays, gl::GL_TRIANGLES, 0, 3);
            return m_output.read_rgba();
        };
        // Read the resolved RGBA normals directly. Only depth needs bit packing.
        normals.clear();
        if (m_normal) {
            unsigned fbo = 0;
            gl::glGenFramebuffers(1, &fbo);
            gl::glBindFramebuffer(gl::GL_FRAMEBUFFER, fbo);
            gl::glFramebufferTexture2D(
                gl::GL_FRAMEBUFFER,
                gl::GL_COLOR_ATTACHMENT0,
                gl::GL_TEXTURE_2D,
                std::exchange(m_normal, 0),
                0
            );
            normals = renderer::read_rgba(fbo, target.width, target.height);
            gl::glDeleteFramebuffers(1, &fbo);
        }
        depths = read_depth(std::exchange(m_depth, 0));
        gl::glBindVertexArray(0);
        gl::glBindFramebuffer(gl::GL_FRAMEBUFFER, target.framebuffer);
        gl::glViewport(0, 0, target.width, target.height);
    }

    void release() override {
        m_shader.release();
        m_output.release();
        gl::glDeleteVertexArrays(1, &m_vao);
        m_vao = 0;
    }

    // Read-back normals and depths.
    std::vector<std::uint8_t> normals, depths;

private:
    renderer::FrameBuffer m_output;  // Copy target.
    renderer::Shader m_shader;       // Copy shader.
    // Vertex array, and the captured normal and depth textures.
    unsigned m_vao = 0, m_normal = 0, m_depth = 0;
};
}  // namespace openrac::test
