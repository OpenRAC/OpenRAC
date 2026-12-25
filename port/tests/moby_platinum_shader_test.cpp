// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A mod's platinum (interface 1.23) as the production mesh.frag draws it: a grey texel lit gold,
// as Going Commando's bolt coins are (a grey texture lit gold by light set 13), comes out a cool
// white, and so does a gold glow packet. Without the material both are drawn as the texel times
// their colour, as before.
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "check.h"
#include "polaris/assets/textures/texture_pool.h"
#include "polaris/core/framebuffer.h"
#include "polaris/core/renderer.h"
#include "polaris/core/shader.h"
#include "polaris/enhanced/viewer/probe_lighting.h"
#include "renderer_gl_context.h"
#include "scene_shaders.h"
#include "tests/graph_fixture.h"

using namespace openrac;
using namespace openrac::gl;

namespace {

// The side of the square frame drawn into, in pixels.
constexpr int kSize = 16;
// The mod material values the vertex hands mesh.frag: none, and platinum.
constexpr int kMaterialNone = 0;
constexpr int kMaterialPlatinum = 2;
// The coin texture's grey (level textures moby_0022 and its kind: 87..118 of 255).
constexpr unsigned char kGrey = 110;
// A gold vertex colour, 0x80 = 1.0 as mesh.vert gives it.
constexpr std::array<float, 4> kGold = {1.0f, 0.75f, 0.25f, 1.0f};

// mesh.frag's inputs, a full-screen triangle with the vertex colour, material and glow the test
// gives; no normal, so no highlight (the view is the test's own).
const std::string kVertex = R"(#version 410 core
uniform vec4 test_colour;
uniform int test_material;
uniform int test_glow;
out vec2 v_uv;
out vec3 v_stq;
out vec4 v_colour;
out vec3 v_normal;
out vec3 v_world_position;
out vec4 v_probe_multiplier;
flat out vec4 v_probe_selector;
flat out int v_lit;
flat out int v_glow;
flat out int v_mod_material;
flat out vec3 v_mod_rgb;
out vec3 v_script_emission;
flat out vec3 v_probe_ambient;
out vec3 v_emission_colour;
out vec2 v_fog_w;
void main(){
 vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);
 gl_Position=vec4(p*2-1,0,1);v_uv=p;v_stq=vec3(p,1);
 v_colour=test_colour;v_normal=vec3(0);v_world_position=vec3(0);
 v_probe_multiplier=vec4(1);v_probe_selector=vec4(0);v_lit=1;v_glow=test_glow;
 v_mod_material=test_material;v_mod_rgb=vec3(1);
 v_script_emission=vec3(0);v_probe_ambient=vec3(0);v_emission_colour=vec3(0);v_fog_w=vec2(0,1);
})";

// A pixel read back, each channel from 0 to 1.
struct Colour {
    // The red, green and blue channels.
    float r = 0, g = 0, b = 0;

    // Returns the Rec. 601 luminance of the colour.
    [[nodiscard]] float luminance() const { return 0.299f * r + 0.587f * g + 0.114f * b; }
};

// The production mesh.frag, the coin's grey texture and a small frame to draw into.
//
// Owns its GL objects; not copied or moved. Needs a current GL context.
class Fixture {
public:
    // Makes an empty fixture; create() builds it.
    Fixture() = default;

    // Deletes the vertex array; the other members free their own objects.
    ~Fixture() { glDeleteVertexArrays(1, &m_vao); }

    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;
    Fixture(Fixture&&) = delete;
    Fixture& operator=(Fixture&&) = delete;

    // Returns why create() failed.
    const std::string& error() const { return m_error; }

    // Builds the production mesh.frag and a uniform grey texture.
    bool create() {
        const std::string fragment = lighting::probe_mesh_fragment(scene::shaders::mesh_frag);

        // A shader that does not build leaves its log in m_error.
        if (!m_shader.build("platinum mesh", kVertex, fragment, m_error)) {
            return false;
        }

        glGenVertexArrays(1, &m_vao);
        glBindVertexArray(m_vao);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        renderer::Rgba8Image image(8, 8);

        // Every texel the coin's grey, fully opaque.
        for (std::size_t i = 0; i < image.pixels.size(); i += 4) {
            image.pixels[i] = image.pixels[i + 1] = image.pixels[i + 2] = kGrey;
            image.pixels[i + 3] = 255;
        }

        m_source =
            m_pool.add(std::move(image), renderer::AlphaScale::Full, "coin grey", false, true);
        m_texture = m_pool.gpu_texture(m_source);

        return m_frame.create(kSize, kSize, m_error);
    }

    // Returns the centre pixel drawn with `material` on a gold surface (`glow` 0) or glow packet.
    Colour draw(int material, int glow) {
        glBindFramebuffer(GL_FRAMEBUFFER, m_frame.id());
        glViewport(0, 0, kSize, kSize);
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, m_texture);
        m_shader.use();
        m_pool.bind_upscaled_texture_colours(m_source, m_shader, renderer::TextureFilter::Normal);
        glUniform4f(m_shader.uniform("test_colour"), kGold[0], kGold[1], kGold[2], kGold[3]);
        glUniform1i(m_shader.uniform("test_material"), material);
        glUniform1i(m_shader.uniform("test_glow"), glow);
        glUniform1i(m_shader.uniform("glow_pass"), glow);
        glUniform4f(m_shader.uniform("material_colour"), 1, 1, 1, 1);
        glUniform1f(m_shader.uniform("material_diffuse_scale"), 1);
        glUniform1i(m_shader.uniform("textured"), 1);
        glUniform1i(m_shader.uniform("tcc"), 1);
        glUniform1f(m_shader.uniform("tex_alpha_scale"), 0.5f);
        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
        const auto out = m_frame.read_rgba();
        const std::size_t at = (std::size_t{kSize / 2} * kSize + kSize / 2) * 4;

        return {out[at] / 255.0f, out[at + 1] / 255.0f, out[at + 2] / 255.0f};
    }

private:
    // The production mesh.frag with the test's vertex shader.
    renderer::Shader m_shader;
    // The pool that holds the grey texture.
    renderer::TexturePool m_pool;
    // The frame drawn into and read back.
    renderer::FrameBuffer m_frame;
    // The pool's handle for the grey texture.
    renderer::TextureHandle m_source = 0;
    // The empty vertex array for the full-screen triangle, and the grey's GL texture.
    unsigned m_vao = 0, m_texture = 0;
    // Why create() failed.
    std::string m_error;
};

// Whether `c` is the grey texel times the gold colour, to a step of 8 bits (the unchanged path).
bool gold(const Colour& c) {
    const float t = kGrey / 255.0f;
    const float step = 1.5f / 255.0f;

    return std::fabs(c.r - t * kGold[0]) <= step && std::fabs(c.g - t * kGold[1]) <= step
           && std::fabs(c.b - t * kGold[2]) <= step;
}

// Whether `c` is a cool white: bluer than it is red, green between, and near grey (red at least
// 70% of blue: mesh.frag's kPlatinumTint has 0.86 to 1.16).
bool cool_white(const Colour& c) {
    return c.b > c.r && c.g >= c.r && c.g <= c.b && c.r >= 0.7f * c.b;
}

// Prints `c` under `name`, so a failing run shows the colours it drew.
void print(const char* name, const Colour& c) {
    std::printf("%-18s %.3f %.3f %.3f (luminance %.3f)\n", name, c.r, c.g, c.b, c.luminance());
}

}  // namespace

// Draws gold and platinum, surface and glow, and checks the colours; skips with no GL context.
int main() {
    test::GlContext context;
    std::string error;

    // A machine without Vulkan skips the test.
    if (!context.open(error, 320, 240)) {
        std::puts(error.c_str());
        return test::kSkip;
    }

    Fixture fixture;

    // The production shader must build; a failure is a test failure.
    if (!fixture.create()) {
        std::puts(fixture.error().c_str());
        return 1;
    }

    const Colour surface = fixture.draw(kMaterialNone, 0);
    const Colour platinum = fixture.draw(kMaterialPlatinum, 0);
    const Colour glow = fixture.draw(kMaterialNone, 1);
    const Colour platinum_glow = fixture.draw(kMaterialPlatinum, 1);

    print("gold", surface);
    print("platinum", platinum);
    print("gold glow", glow);
    print("platinum glow", platinum_glow);

    // No material: the texel times its colour, surface and glow alike.
    CHECK(gold(surface));
    CHECK(gold(glow));
    // Platinum: a gold-lit grey texture is no longer gold, and no darker than the gold was.
    CHECK(cool_white(platinum));
    CHECK(platinum.luminance() >= surface.luminance());
    // A platinum moby's glow packet is silver too, brighter than the gold one but not blown out
    // (kPlatinumColourGain, 1.35).
    CHECK(cool_white(platinum_glow));
    CHECK(platinum_glow.luminance() >= glow.luminance());
    CHECK(platinum_glow.luminance() <= 1.5f * glow.luminance());

    return test::result();
}
