// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Independent 4x4 CPU reconstruction against the production fragment helper.
// The expected texels come from the scalar reference in tests/texture_filter_reference.h, the
// bounds are the error the two are allowed apart, and the trace hashes pin the GL calls.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <exception>
#include <optional>
#include <string>
#include <vector>

#include "check.h"
#include "enhanced/renderer/texture_upscale.h"
#include "enhanced/viewer/probe_lighting.h"
#include "renderer/frame/colour_graph.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/gl/shader.h"
#include "renderer/renderer.h"
#include "renderer/settings/render_opt.h"
#include "renderer/textures/texture_pool.h"
#include "renderer_gl_context.h"
#include "renderer_shaders.h"
#include "scene/level_renderer.h"
#include "scene/screenshot.h"
#include "scene_shaders.h"
#include "tests/gl_trace.h"
#include "tests/graph_fixture.h"
#include "tests/texture_filter_reference.h"
using namespace openrac;
using namespace openrac::gl;

namespace {
using test::texture_reference::edge_reference;
using test::texture_reference::reference;
// The two filters' names for the messages, in TextureFilter's order.
constexpr const char* kNames[] = {"normal", "edge-aware"};
// A full-screen triangle with its texture coordinates.
constexpr const char* kVertex = R"(#version 410 core
out vec2 uv;
void main() {
 vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);
 uv=p; gl_Position=vec4(p*2.0-1.0,0,1);
})";

// Returns a fragment shader that samples through the production helper the renderer inserts.
std::string fragment() {
    return "#version 410 core\n"
           "uniform sampler2D tex_T0; in vec2 uv; out vec4 colour;\n"
           "// OPENRAC_UPSCALED_TEXTURE_COLOURS_SOURCE\n"
           "void main(){colour=sample_upscaled_texture_colours(uv);}";
}

// A full-screen triangle with every output the material shaders read, set to neutral values.
const std::string kMaterialVertex = R"(#version 410 core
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
 v_colour=vec4(1);v_normal=vec3(0,0,1);v_world_position=vec3(0);
 v_probe_multiplier=vec4(1);v_probe_selector=vec4(0);v_lit=1;v_glow=0;v_mod_material=0;v_mod_rgb=vec3(1);
 v_script_emission=vec3(0);v_probe_ambient=vec3(0);v_emission_colour=vec3(0);v_fog_w=vec2(0,1);
})";

// One production material path and the switches it draws with.
struct PathCase {
    // The path's name, for the messages.
    const char* name;
    // The material's cutout, translucent, metal and effect switches.
    int cutout, translucent, metal, effect;
    // The fragment shader: 0 the mesh, 1 the sky, 2 the direct pass.
    int kind = 0;
};

// Every material path whose colour goes through the reconstruction.
const PathCase kCases[] =
    {{"character", 0, 0, 0, 0},
     {"ship reflection", 0, 0, 1, 0},
     {"cutout", 1, 0, 0, 0},
     {"cutout translucent", 1, 1, 0, 0},
     {"mesh effect", 0, 0, 0, 1},
     {"sky", 0, 0, 0, 0, 1},
     {"world liquid/particle", 0, 0, 0, 0, 2}};

// Produces coloured texels with an independent checkerboard alpha mask.
std::vector<unsigned char> fixture_pixels() {
    std::vector<unsigned char> pixels(std::size_t{8} * 8 * 4);

    // Each texel of the 8 x 8 source.
    for (int y = 0; y < 8; ++y) {
        // Each texel of the row.
        for (int x = 0; x < 8; ++x) {
            const auto offset = (static_cast<std::size_t>(y) * 8 + x) * 4;

            // Each colour channel a different step of the pattern, so neighbours differ.
            for (int channel = 0; channel < 3; ++channel) {
                pixels[offset + channel] =
                    static_cast<unsigned char>((x * 37 + y * 53 + channel * 71) % 256);
            }

            pixels[offset + 3] = ((x / 2 + y / 2) % 2) ? 255 : 0;
        }
    }

    return pixels;
}

// Produces 4/255 bands above a larger colour discontinuity, with alternating alpha.
std::vector<unsigned char> ramp_pixels(int n) {
    std::vector<unsigned char> ramp(static_cast<std::size_t>(n) * n * 4);

    // Each texel of the `n` x `n` source.
    for (int y = 0; y < n; ++y) {
        // Each texel of the row.
        for (int x = 0; x < n; ++x) {
            const auto i = (static_cast<std::size_t>(y) * n + x) * 4;

            // The top 16 rows step by 4 every 8 columns; below them is a sharp dark and light edge.
            if (y < 16) {
                ramp[i] = static_cast<unsigned char>(96 + (x / 8) * 4);
            } else {
                // The lower rows' edge: dark left of column 16, light right of it.
                ramp[i] = x < 16 ? 32 : 224;
            }

            ramp[i + 1] = static_cast<unsigned char>(y < 16 ? ramp[i] + 12 : 64);
            ramp[i + 2] = static_cast<unsigned char>(y < 16 ? ramp[i] + 24 : 128);
            ramp[i + 3] = (x + y) % 2 ? 255 : 0;
        }
    }

    return ramp;
}

// Compares a 64x64 readback with independent RGB reconstruction and original alpha.
int sampled_error(
    const std::vector<unsigned char>& output,
    const test::texture_reference::Image& source,
    const test::texture_reference::Image& edge,
    bool reconstructed
) {
    int maximum = 0;

    // Output rows are read top-down while the source sampling coordinates increase upward.
    for (int y = 0; y < 64; ++y) {
        // Each texel of the row.
        for (int x = 0; x < 64; ++x) {
            // Each channel, alpha included.
            for (int channel = 0; channel < 4; ++channel) {
                // Reconstruction changes RGB only, preserving the source's alpha coverage.
                const auto& image = reconstructed && channel != 3 ? edge : source;

                const int expected = static_cast<int>(
                    std::lround(255 * reference(image, (x + .5) / 64, 1 - (y + .5) / 64, channel))
                );
                const auto offset = (static_cast<std::size_t>(y) * 64 + x) * 4 + channel;

                maximum = std::max(maximum, std::abs(expected - int(output[offset])));
            }
        }
    }

    return maximum;
}

// Checks that every texel of the RGBA `pixels` is the opaque grey `grey`.
void check_grey(const std::vector<std::uint8_t>& pixels, std::size_t grey) {
    // Every texel holds the source's own grey.
    for (std::size_t p = 0; p + 3 < pixels.size(); p += 4) {
        CHECK(pixels[p] == grey);
        CHECK(pixels[p + 1] == grey);
        CHECK(pixels[p + 2] == grey);
        CHECK(pixels[p + 3] == 255);
    }
}

// Owns production filtering resources while the caller's graphics context remains open.
class FilterFixture {
public:
    FilterFixture() = default;

    // Releases the vertex array before the caller closes its context.
    ~FilterFixture() { glDeleteVertexArrays(1, &m_vao); }

    FilterFixture(const FilterFixture&) = delete;
    FilterFixture& operator=(const FilterFixture&) = delete;
    FilterFixture(FilterFixture&&) = delete;
    FilterFixture& operator=(FilterFixture&&) = delete;

    // Returns the setup diagnostic when create() cannot build its resources.
    const std::string& error_message() const { return m_error; }

    // Creates the checkerboard source, production shader and output target.
    bool create() {
        // Without the production shader nothing can be filtered; the caller prints the error.
        if (!m_shader.build("live texture filtering", kVertex, fragment(), m_error)) {
            return false;
        }

        CHECK(
            (m_shader.uniform("upscaled_texture_colours_ready") >= 0)
            == enhanced_rendering_available()
        );

        // Only an enhanced build has the reconstruction's provider to install.
        if (enhanced_rendering_available()) {
            auto provider = std::make_unique<enhanced::TextureUpscaler>();

            m_upscaler = provider.get();
            m_pool.set_upscaled_texture_colours(std::move(provider));
        }

        CHECK(m_pool.has_upscaled_texture_colours() == enhanced_rendering_available());
        glGenVertexArrays(1, &m_vao);
        glBindVertexArray(m_vao);
        glDisable(GL_BLEND);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        m_pixels = fixture_pixels();
        renderer::Rgba8Image image(8, 8);

        image.pixels = m_pixels;
        m_source = m_pool.add(std::move(image), renderer::AlphaScale::Full, "fixture", false, true);
        m_texture = m_pool.gl_texture(m_source);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        m_edge_pixels = edge_reference({m_pixels, 8});

        return m_frame.create(64, 64, m_error);
    }

    // Checks both modes against independent scalar samples, including original alpha.
    void test_reference_sampling() {
        // Both filters: normal and edge-aware.
        for (int m = 0; m < 2; ++m) {
            draw(m, 64, 64);
            auto out = m_frame.read_rgba();

            const int maximum = sampled_error(
                out, {m_pixels, 8}, {m_edge_pixels, 16}, m == 1 && enhanced_rendering_available()
            );

            std::printf("reference %s maximum_error %d/255\n", kNames[m], maximum);
            CHECK(maximum <= 2);
        }
    }

    // Record all copies before readback so a later dispatch can overwrite the same scratch buffer.
    void test_shared_scratch() {
        const std::array<int, 4> sizes{8, 8, 16, 8};

        std::array<unsigned, sizes.size()> outputs{};

        // Four sources, two of them the same size, each prepared into the one scratch buffer.
        for (std::size_t i = 0; i < sizes.size(); ++i) {
            const int side = sizes[i];
            renderer::Rgba8Image image(side, side);

            std::fill(image.pixels.begin(), image.pixels.end(), static_cast<unsigned char>(64 * i));
            const auto source =
                m_pool.add(std::move(image), renderer::AlphaScale::Full, "scratch", false, true);
            outputs[i] = m_upscaler->prepare(m_pool.gl_texture(source), side, side, 0, 1);
            CHECK(outputs[i] != 0);
        }

        unsigned framebuffer = 0;

        glGenFramebuffers(1, &framebuffer);

        // Each output read back after all four were recorded.
        for (std::size_t i = 0; i < sizes.size(); ++i) {
            glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
            glFramebufferTexture2D(
                GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, outputs[i], 0
            );
            const auto pixels = renderer::read_rgba(framebuffer, sizes[i] * 2, sizes[i] * 2);

            CHECK(!pixels.empty());

            check_grey(pixels, 64 * i);
        }

        glDeleteFramebuffers(1, &framebuffer);
    }

    // Checks the unavailable-cache fallback and that minification keeps original sampling.
    void test_fallback_and_minification() {
        // A missing/full cache must fall back to original sampling, with no cubic path.
        draw(0, 64, 64);
        const auto fallback_normal = m_frame.read_rgba();

        draw(1, 64, 64);
        glUniform1i(m_shader.uniform("upscaled_texture_colours_ready"), 0);
        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
        CHECK(m_frame.read_rgba() == fallback_normal);
        CHECK(
            (m_upscaler ? m_upscaler->cache_builds() : 0)
            == (enhanced_rendering_available() ? 1u : 0u)
        );
        CHECK(
            (m_upscaler ? m_upscaler->cache_bytes() : 0)
            == (enhanced_rendering_available() ? 8u * 8u * 16u : 0u)
        );
        m_frame.release();
        CHECK(m_frame.create(4, 4, m_error));
        draw(0, 4, 4);
        const auto base = m_frame.read_rgba();

        draw(1, 4, 4);
        CHECK(m_frame.read_rgba() == base);
    }

    // Checks each production material's colour path while preserving its exact alpha tests.
    void test_materials() {
        m_frame.release();
        CHECK(m_frame.create(64, 64, m_error));

        // Each material path in turn.
        for (const auto& path : kCases) {
            test_material_path(path);
        }
    }

    // Checks independently reconstructed repeat/clamp border neighbourhoods.
    void test_wrapping() {
        // Repeat/clamp variants must reconstruct their own border neighbourhoods.
        // The four combinations of repeat and clamp on S and T.
        for (unsigned wrap = 0; wrap < 4; ++wrap) {
            m_repeat_s = (wrap & 1) != 0;
            m_repeat_t = (wrap & 2) != 0;
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, m_texture);
            glTexParameteri(
                GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, m_repeat_s ? GL_REPEAT : GL_CLAMP_TO_EDGE
            );
            glTexParameteri(
                GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, m_repeat_t ? GL_REPEAT : GL_CLAMP_TO_EDGE
            );
            const auto expected_edge = edge_reference({m_pixels, 8, m_repeat_s, m_repeat_t});

            draw(1, 64, 64);
            const auto out = m_frame.read_rgba();

            const int maximum = sampled_error(
                out,
                {m_pixels, 8, m_repeat_s, m_repeat_t},
                {expected_edge, 16, m_repeat_s, m_repeat_t},
                enhanced_rendering_available()
            );

            std::printf("border wrap %u maximum_error %d/255\n", wrap, maximum);
            CHECK(maximum <= 2);
        }

        m_repeat_s = m_repeat_t = true;
        CHECK(
            (m_upscaler ? m_upscaler->cache_builds() : 0)
            == (enhanced_rendering_available() ? 4u : 0u)
        );
    }

    // Checks source retirement, streamed texture eviction and final cache release.
    void test_cache_retirement() {
        // Only an enhanced build has the cache to retire.
        if (m_upscaler) {
            // Retiring a source must also drop its cached colours before GL can reuse its name.
            m_upscaler->forget(m_texture);
            CHECK(m_upscaler->cache_bytes() == 0);
            draw(1, 64, 64);
            CHECK(m_upscaler->cache_builds() == 5);
            const auto persistent_bytes = m_upscaler->cache_bytes();
            renderer::ImageUpload upload;

            upload.dbp = 64;
            upload.width = upload.height = 8;
            upload.data = m_pixels;
            m_pool.upload(std::move(upload));
            renderer::gs::Tex0 tex0{};

            tex0.tbp0 = 64;
            tex0.tbw = 1;
            tex0.tw = tex0.th = 3;
            const auto streamed = m_pool.resolve(tex0, {});

            m_shader.use();
            m_pool.bind_upscaled_texture_colours(
                streamed, m_shader, renderer::TextureFilter::EdgeAware
            );
            CHECK(m_upscaler->cache_bytes() == persistent_bytes * 2);

            // The streamed texture is evicted once it has gone unused for kKeepFrames frames.
            for (unsigned i = 0; i < renderer::TexturePool::kKeepFrames; ++i) {
                m_pool.end_frame();
            }

            CHECK(m_upscaler->cache_bytes() == persistent_bytes);

            draw(1, 64, 64);
            const auto expected = m_frame.read_rgba();

            m_pool.clear_upscaled_texture_colours();
            CHECK(m_upscaler->cache_bytes() == 0);
            CHECK(m_pool.gl_texture(m_source) == m_texture);
            draw(1, 64, 64);
            CHECK(m_frame.read_rgba() == expected);
            CHECK(m_upscaler->cache_bytes() == persistent_bytes);
        }

        CHECK(glGetError() == GL_NO_ERROR);
        m_pool.release_gl();
        CHECK((m_upscaler ? m_upscaler->cache_bytes() : 0) == 0);
    }

    // Checks a quantised ramp, sharp colour edge and transparent coverage together.
    void test_debanding(const std::string& output_directory) {
        constexpr int kRampSize = 32;
        const auto ramp = ramp_pixels(kRampSize);
        const auto output = draw_debanding(ramp, kRampSize);

        // With an output folder given, the picture is kept for a person to look at.
        if (!output_directory.empty()) {
            CHECK(scene::write_png(output_directory + "/gradient.png", 64, 64, output));
        }

        check_debanding(output, ramp, kRampSize);
    }

private:
    // Draws one mode using this fixture's current source, output and wrap rules.
    void draw(int m, int w, int h) {
        glBindFramebuffer(GL_FRAMEBUFFER, m_frame.id());
        glViewport(0, 0, w, h);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, m_texture);
        m_shader.use();
        m_pool.bind_upscaled_texture_colours(
            m_source, m_shader, static_cast<renderer::TextureFilter>(m), m_repeat_s, m_repeat_t
        );
        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
    }

    // Draws one production material variant with its authored coverage controls.
    std::vector<unsigned char> material_sample(
        renderer::Shader& material, const PathCase& path, int mode
    ) {
        glBindFramebuffer(GL_FRAMEBUFFER, m_frame.id());
        glViewport(0, 0, 64, 64);
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, m_texture);
        material.use();
        m_pool.bind_upscaled_texture_colours(
            m_source, material, static_cast<renderer::TextureFilter>(mode)
        );
        // The sky pass supplies an identity tint when no override is authored.
        glUniform3f(material.uniform("sky_tint"), 1, 1, 1);
        glUniform4f(material.uniform("material_colour"), 1, 1, 1, 1);
        glUniform1f(material.uniform("material_diffuse_scale"), 1);
        glUniform1i(material.uniform("cutout"), path.cutout);
        glUniform1i(material.uniform("translucent_pass"), path.translucent);
        glUniform1i(material.uniform("metal_pass"), path.metal);
        glUniform1i(material.uniform("effect_pass"), path.effect);
        glUniform1i(material.uniform("textured"), 1);
        glUniform1i(material.uniform("tcc"), 1);
        glUniform1f(material.uniform("tex_alpha_scale"), 0.5f);
        openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);

        return m_frame.read_rgba();
    }

    // Checks one material against normal filtering before advancing to the next variant.
    void test_material_path(const PathCase& path) {
        renderer::Shader material;
        std::string vs = kMaterialVertex;

        std::string fs = path.kind == 1 ? scene::shaders::sky_frag
                                        : lighting::probe_mesh_fragment(scene::shaders::mesh_frag);

        // The direct pass needs its own outputs from the vertex stage, not mesh.frag's fog pair.
        if (path.kind == 2) {
            fs = renderer::shaders::direct_frag;
            fs.insert(fs.find('\n') + 1, "#define OPENRAC_UPSCALED_TEXTURE_COLOURS 1\n");
            // direct.frag takes F itself, not mesh.frag's F and w.
            const std::string fog_out = "out vec2 v_fog_w;";
            const std::string fog_set = "v_fog_w=vec2(0,1);";

            vs.replace(vs.find(fog_out), fog_out.size(), "out float v_fog;out float v_colour_w;");
            vs.replace(vs.find(fog_set), fog_set.size(), "v_fog=0;v_colour_w=1;");
            vs.replace(
                vs.find("v_colour=vec4(1)"),
                std::string("v_colour=vec4(1)").size(),
                "v_colour=vec4(128)"
            );
        }

        // A material that does not build has nothing to compare; its error is printed.
        if (!material.build(path.name, vs, fs, m_error)) {
            std::puts(m_error.c_str());
            CHECK(false);
            return;
        }

        const auto normal = material_sample(material, path, 0);
        const auto image = material_sample(material, path, 1);
        int changed = 0;

        // Alpha remains exact even where the enhanced colour reconstruction changes RGB.
        for (std::size_t i = 0; i < image.size(); i += 4) {
            CHECK(image[i + 3] == normal[i + 3]);
            changed += image[i] != normal[i] || image[i + 1] != normal[i + 1]
                       || image[i + 2] != normal[i + 2];
        }

        CHECK(enhanced_rendering_available() ? changed > 0 : changed == 0);
        std::printf("material %s edge-aware RGB_changed %d alpha_exact\n", path.name, changed);
    }

    // Produces the debanded image while the temporary source and cache remain alive.
    std::vector<unsigned char> draw_debanding(const std::vector<unsigned char>& ramp, int n) {
        renderer::TexturePool candidate;

        candidate.set_upscaled_texture_colours(std::make_unique<enhanced::TextureUpscaler>());
        renderer::Rgba8Image image(n, n);

        image.pixels = ramp;
        const auto handle = candidate.add(
            std::move(image), renderer::AlphaScale::Full, "deband fixture", false, true
        );
        glBindFramebuffer(GL_FRAMEBUFFER, m_frame.id());
        glViewport(0, 0, 64, 64);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, candidate.gl_texture(handle));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        m_shader.use();
        // A fresh cache inside a graphics pass reproduces first-frame sky upscaling.
        CHECK(
            renderer::colour_pass(
                "upscale cache miss in colour pass",
                {m_frame.id(), 64, 64},
                [&] {
                    candidate.bind_upscaled_texture_colours(
                        handle, m_shader, renderer::TextureFilter::EdgeAware, false, false
                    );
                    openrac::test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
                },
                renderer::ColourAttachments::Colour
            )
        );
        const auto output = m_frame.read_rgba();

        candidate.release_gl();

        return output;
    }

    // Compares RGB, alpha, colour edges and residual band steps against the scalar oracle.
    void check_debanding(
        const std::vector<unsigned char>& output, const std::vector<unsigned char>& ramp, int n
    ) {
        const auto expected = edge_reference({ramp, n, false, false});
        int maximum = 0;
        int alpha_error = 0;

        // Each texel of the 64 x 64 output, against the reference flipped to GL's rows.
        for (int y = 0; y < 64; ++y) {
            // Each texel of the row.
            for (int x = 0; x < 64; ++x) {
                // The colour channels; alpha is compared to the source's own below.
                for (int c = 0; c < 3; ++c) {
                    maximum = std::max(
                        maximum,
                        std::abs(
                            int(output[(static_cast<std::size_t>(y) * 64 + x) * 4 + c])
                            - int(expected[(static_cast<std::size_t>(63 - y) * 64 + x) * 4 + c])
                        )
                    );
                }

                const int alpha = static_cast<int>(std::lround(
                    255 * reference({ramp, n, false, false}, (x + .5) / 64, 1 - (y + .5) / 64, 3)
                ));
                alpha_error = std::max(
                    alpha_error,
                    std::abs(alpha - int(output[(static_cast<std::size_t>(y) * 64 + x) * 4 + 3]))
                );
            }
        }

        std::printf("deband maximum_error %d/255 alpha_error %d/255\n", maximum, alpha_error);
        CHECK(maximum <= 3);
        CHECK(alpha_error <= 1);
        // Far inside each solid side of the sharp edge, cleanup must preserve colour exactly.
        CHECK(output[(std::size_t{8} * 64 + 8) * 4] == 32);
        CHECK(output[(std::size_t{8} * 64 + 56) * 4] == 224);
        // The selected ramp row crossed 4/255 bands before debanding.
        int maximum_step = 0;

        // Row 48 crosses the top ramp's bands from column 5 to 59.
        for (int x = 5; x < 60; ++x) {
            maximum_step = std::max(
                maximum_step,
                std::abs(
                    int(output[(std::size_t{48} * 64 + x) * 4])
                    - int(output[(std::size_t{48} * 64 + x - 1) * 4])
                )
            );
        }

        CHECK(maximum_step <= 2);
    }

    renderer::Shader m_shader;     // Production sampling shader.
    renderer::TexturePool m_pool;  // Owns the source and optional cached-colour provider.
    enhanced::TextureUpscaler* m_upscaler = nullptr;  // Borrowed from pool until its destruction.
    renderer::FrameBuffer m_frame;         // Output for both modes and material variants.
    renderer::TextureHandle m_source = 0;  // Source handle owned by pool.
    unsigned m_vao = 0, m_texture = 0;     // Owns the vertex array; texture is borrowed from pool.
    bool m_repeat_s = true, m_repeat_t = true;           // Current source wrapping rules.
    std::vector<unsigned char> m_pixels, m_edge_pixels;  // Original and scalar cached texels.
    std::string m_error;                                 // Setup and shader diagnostics.
};

}  // namespace

int main(int argc, char** argv) try {
    test::GlContext context;
    std::string error;

    // Without a graphics context there is nothing to draw; ctest counts the run as skipped.
    if (!context.open(error, 1280, 720)) {
        std::puts(error.c_str());
        return test::kSkip;
    }

    // Only the Vulkan renderer's calls are pinned: OpenGL names its objects itself.
    std::optional<test::GlTrace> trace;

    // The trace is only taken under Vulkan, where it is pinned.
    if (is_vulkan()) {
        trace.emplace();
    }

    FilterFixture fixture;

    // Without the fixture's resources no test can run; the error is printed.
    if (!fixture.create()) {
        std::puts(fixture.error_message().c_str());
        return 1;
    }

    fixture.test_reference_sampling();
    fixture.test_fallback_and_minification();
    fixture.test_materials();
    fixture.test_wrapping();
    fixture.test_cache_retirement();

    // The debanding needs the reconstruction, which only an enhanced build has.
    if (enhanced_rendering_available()) {
        fixture.test_debanding(argc == 2 ? argv[1] : "");
    }

    // The scratch buffer is the reconstruction's, which only an enhanced build has.
    if (enhanced_rendering_available()) {
        fixture.test_shared_scratch();
    }

    // Pinned before the refactor of enhanced/renderer: every GL call above, in order.
    if (trace) {
        const bool on = enhanced_rendering_available();
        test::check_trace(
            *trace,
            on ? "upscaling on" : "upscaling off",
            on ? "5d674f2a821f3203" : "04ff1f7671b8c140"
        );
    }

    return test::result();
} catch (const std::exception& failure) {
    std::fprintf(stderr, "%s\n", failure.what());
    return 1;
} catch (...) {
    return 1;
}
