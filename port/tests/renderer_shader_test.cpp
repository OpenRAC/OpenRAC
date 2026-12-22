// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The shaders as OpenGL ES 3.2 reads them (renderer/gl/shader.h, es_source): the translation
// itself, without a context, and then every program whose sources stand alone (the direct
// renderer's, the effect renderer's, the viewer's mesh and sky) built on whatever context the test
// gets: OpenGL 4.1, or ES 3.2 under OPENRAC_GL_API=es (renderer_shader_es). The world's programs
// are built by world_gl_smoke. Then a multisampled frame resolved and read back, as the frontend
// draws one (with GL_EXT_multisampled_render_to_texture on an ES driver that has it,
// renderer/gl/framebuffer.h). Skipped (exit 77) where no context can be made. The expected texts
// follow the translation's rules; the SPIR-V opcodes are the specification's.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "check.h"
#include "enhanced/viewer/probe_lighting.h"
#include "gl_trace.h"
#include "renderer/gl/framebuffer.h"
#include "renderer/gl/gl.h"
#include "renderer/gl/shader.h"
#include "renderer/gl/shader_precision.h"
#include "renderer/settings/render_opt.h"
#include "renderer/world/gpu.h"
#include "renderer_gl_context.h"
#include "renderer_shaders.h"
#include "scene/terrain_morph_shader.h"
#include "scene_shaders.h"
#include "tests/graph_fixture.h"
#ifdef OPENRAC_VULKAN
#include "enhanced_viewer_shaders.h"
#include "renderer/vulkan/passes/native_compute.h"
#include "renderer/vulkan/pipelines/shader_backend.h"
#include "renderer/vulkan/pipelines/shader_compiler.h"
#include "renderer/vulkan/vkgl.h"
#endif

namespace {

const openrac::gl::GLubyte* OPENRAC_GLAPI trace_renderer_name(openrac::gl::GLenum) {
    return reinterpret_cast<const openrac::gl::GLubyte*>("llvmpipe test renderer");
}

// The device-name query must not enter the hash compared to a saved reference.
void test_trace_snapshot() {
    auto previous = openrac::gl::glGetString;
    openrac::gl::glGetString = trace_renderer_name;
    {
        const openrac::test::GlTrace trace;
        const auto expected = trace.hash();
        openrac::test::check_trace(trace, "trace snapshot", expected);
        CHECK(trace.calls() == 1);
    }
    openrac::gl::glGetString = previous;
}

using openrac::renderer::es_source;
using openrac::renderer::Shader;

// Returns whether `text` holds `part`.
bool contains(const std::string& text, const char* part) {
    return text.find(part) != std::string::npos;
}

// Checks that a GLSL 4.10 source becomes ES 3.2, with or without the noperspective and clip
// distance extensions, and that other sources are left alone.
void test_translation() {
    const std::string source =
        "#version 410 core\nnoperspective out vec4 v;\nvoid main() { gl_ClipDistance[0] = 1.0; }\n";

    const std::string with = es_source(source, true, true);

    CHECK(with.rfind("#version 320 es\n", 0) == 0);
    CHECK(contains(with, "#extension GL_NV_shader_noperspective_interpolation : require"));
    CHECK(contains(with, "#extension GL_EXT_clip_cull_distance : require"));
    CHECK(contains(with, "precision highp float;"));
    CHECK(contains(with, "precision highp usamplerBuffer;"));
    CHECK(contains(with, "noperspective out vec4 v;"));
    CHECK(contains(with, "gl_ClipDistance[0]"));
    CHECK(!contains(with, "410"));

    const std::string without = es_source(source, false, false);

    CHECK(!contains(without, "#extension"));
    CHECK(!contains(without, "noperspective"));
    CHECK(contains(without, "out vec4 v;"));
    CHECK(!contains(without, "gl_ClipDistance"));
    CHECK(contains(without, "float openrac_clip_distance[8];"));
    CHECK(contains(without, "openrac_clip_distance[0] = 1.0;"));

    // A source that is not GLSL 4.10 is left alone.
    const std::string other = "#version 300 es\nvoid main() {}\n";

    CHECK(es_source(other, false, false) == other);
}

// Builds the program `name` from `vertex` and `fragment` and checks that it links.
void build(const char* name, const char* vertex, const char* fragment) {
    Shader shader;
    std::string error;
    const bool ok = shader.build(name, vertex, fragment, error);

    // Print the compiler's text, so a failure shows why.
    if (!ok) {
        std::fprintf(stderr, "%s\n", error.c_str());
    }

    CHECK(ok);
    shader.release();
}

// A 4x frame cleared to one colour reads back as that colour, through resolved() and read_rgba().
void test_multisampled() {
    using namespace openrac::gl;
    openrac::renderer::FrameBuffer frame;
    std::string error;
    const bool made = frame.create(16, 8, error, 4);

    // Print the error, so a failure shows why.
    if (!made) {
        std::fprintf(stderr, "%s\n", error.c_str());
    }

    CHECK(made);

    // A frame that was not made has nothing to read back.
    if (!made) {
        return;
    }

    std::printf(
        "multisampled frame: %d samples, %s\n",
        frame.samples(),
        frame.resolves_itself() ? "resolved by the GPU" : "resolved by a copy"
    );
    glBindFramebuffer(GL_FRAMEBUFFER, frame.id());
    glViewport(0, 0, 16, 8);
    glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    const std::vector<std::uint8_t> pixels = frame.read_rgba();

    CHECK(pixels.size() == std::size_t{16} * 8u * 4u);
    CHECK(
        pixels.size() >= 4 && pixels[0] == 255 && pixels[1] == 0 && pixels[2] == 0
        && pixels[3] == 255
    );
    CHECK(pixels.size() >= 4 && pixels[pixels.size() - 4] == 255 && pixels[pixels.size() - 3] == 0);
    CHECK(glGetError() == GL_NO_ERROR);
    frame.release();
}

#ifdef OPENRAC_VULKAN
// Exercises the actual shader's two-tier parent morph, including a fixed boundary vertex.
void test_terrain_morph() {
    using namespace openrac;
    using namespace openrac::gl;
    Shader shader;
    renderer::FrameBuffer frame;
    std::string error;
    const auto vertex = scene::terrain_morph_vertex(R"(#version 410 core
flat out vec4 value;
void main() {
    vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
    gl_Position = vec4(p * 2 - 1, 0, 1);
    TerrainVertex vertex = terrain_morph(TerrainVertex(vec3(0.5, 0, 2), vec3(0, 1, 0), vec2(1), vec4(1)));
    uvec2 tie_slots;
    tie_morph_vertex(vertex.position, vertex.normal, mat4(1), tie_slots);
    value = vec4(vertex.position.z * 0.25, vertex.normal.y, vertex.uv.x, vertex.colour.r);
})");
    const bool built = shader.build(
        "terrain refinement test",
        vertex,
        R"(#version 410 core
flat in vec4 value;
out vec4 colour;
void main() { colour = value; }
)",
        error
    );
    CHECK(built);
    if (!built || !frame.create(8, 8, error)) {
        std::fprintf(stderr, "%s\n", error.c_str());
        CHECK(false);
        return;
    }
    const auto f = [](float v) {
        return std::bit_cast<std::uint32_t>(v);
    };
    // Common nodes 0/1, midpoint 2 (LOD01), refined node 3 (LOD0).
    std::array<std::uint32_t, 68> words{4, 4, 4,       0, f(0),   f(0), f(0), 0,
                                        0, 0, f(.05f), 0, 0,      0,    0,    0,
                                        0, 0, 0,       0, f(2),   f(0), f(0), 0,
                                        0, 0, f(.05f), 0, 0,      0,    0,    0,
                                        0, 0, 0,       0, f(1),   f(0), f(1), 1,
                                        0, 1, f(.05f), 0, 0,      0,    0,    0,
                                        0, 0, 0,       0, f(.5f), f(0), f(2), 2,
                                        0, 2, f(.05f), 0, 0,      0,    0,    0,
                                        0, 0, 0,       0};
    // Parent 0 has different shading and texture attributes from the refining vertex.
    words[13] = f(.25f);
    words[15] = f(.5f);
    words[16] = f(.75f);
    renderer::world::RecordBuffer buffer;
    buffer.upload(words, renderer::world::RecordBuffer::Format::Rgba32ui, false);
    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glBindFramebuffer(GL_FRAMEBUFFER, frame.id());
    glViewport(0, 0, 8, 8);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    shader.use();
    buffer.bind(0);
    glUniform1i(shader.uniform("terrain_morph_records"), 0);
    glUniform1i(shader.uniform("terrain_morph_first"), 0);
    glUniform1i(shader.uniform("terrain_morph_count"), 3);
    glUniform1f(shader.uniform("terrain_morph_scale"), 1.f);
    auto check = [&](float depth, float expected) {
        glUniform4f(shader.uniform("terrain_morph_depth"), 0, 0, 0, depth);
        test::graph_draw(glDrawArrays, GL_TRIANGLES, 0, 3);
        const auto pixels = frame.read_rgba();
        CHECK(!pixels.empty() && std::abs(float(pixels[0]) - expected * 255.f / 4.f) <= 1.f);
        if (expected == 0 && pixels.size() >= 4) {
            CHECK(std::abs(float(pixels[1]) - .25f * 255.f) <= 1.f);
            CHECK(std::abs(float(pixels[2]) - .5f * 255.f) <= 1.f);
            CHECK(std::abs(float(pixels[3]) - .75f * 255.f) <= 1.f);
        }
    };
    check(20, 2);
    check(30, 1.25f);
    check(35, .6875f);
    check(40, 0);
    check(50, 0);
    check(60, 0);
    glUniform1i(shader.uniform("terrain_morph_count"), 0);
    check(60, 2);
    // A tie has two authored displacement ranges and its factor follows the instance centre.
    const std::array<std::uint32_t, 24> tie_words{1,       1,     1,    0,    f(0),  f(0),
                                                  f(0),    f(10), f(0), f(0), f(-1), f(20),
                                                  f(0),    f(1),  f(0), 4096, f(0),  f(0),
                                                  f(-.5f), f(30), f(0), f(1), f(0),  4096};
    buffer.upload(tie_words, renderer::world::RecordBuffer::Format::Rgba32ui, false);
    buffer.bind(0);
    glUniform1i(shader.uniform("tie_morph_first"), 0);
    glUniform1i(shader.uniform("tie_morph_count"), 3);
    glUniform1f(shader.uniform("tie_morph_scale"), 1.f);
    check(10, 2);
    check(15, 1.5f);
    check(19, 1.1f);
    check(20, 2);
    check(25, 1.75f);
    check(30, 2);
    glBindVertexArray(0);
    glDeleteVertexArrays(1, &vao);
    buffer.release();
    frame.release();
    shader.release();
}
#endif

// Checks that the constant pass makes a listed uniform a constant and leaves the others alone.
void test_shader_constants() {
    const auto fixed = openrac::renderer::shader_constants(
        "#version 410 core\nuniform int mode;\nuniform int mode_extra;\n",
        {{"mode", -2}, {"absent", 1}}
    );
    CHECK(fixed == "#version 410 core\nconst int mode = -2;\nuniform int mode_extra;\n");
}

#ifdef OPENRAC_VULKAN
// One program's stages, the controls fixed in its variant, and the definitions that select it.
struct Specialisation {
    // The name printed.
    const char* name;
    // The vertex stage, or empty.
    std::string vertex;
    // The fragment stage, or empty.
    std::string fragment;
    // The compute stage, or empty.
    std::string compute;
    // The controls made constants.
    std::initializer_list<openrac::renderer::ShaderIntConstant> controls;
    // The lines added after each version line.
    std::string_view definitions;
};

// Returns the number of conditional branches in the SPIR-V `code`.
unsigned conditional_branches(const std::vector<std::uint32_t>& code) {
    unsigned count = 0;

    // Each instruction after the five header words packs its word count above its opcode.
    for (std::size_t at = 5; at < code.size();) {
        const auto words = code[at] >> 16;

        // A zero or overlong count ends the walk rather than reading past the code.
        if (!words || words > code.size() - at) {
            break;
        }

        count += (code[at] & 0xffffu) == 250u;  // OpBranchConditional
        at += words;
    }

    return count;
}

// Returns `source` with the definitions of `spec` after its version line and its controls made
// constants.
std::string specialise(std::string source, const Specialisation& spec) {
    // An empty stage stays empty; others get the definitions after their version line.
    if (!source.empty()) {
        source.insert(source.find('\n') + 1, spec.definitions);
    }

    return openrac::renderer::shader_constants(std::move(source), spec.controls);
}

// Inspect generated bytecode, not just source text: fixed branches must disappear.
void report(const Specialisation& spec) {
    openrac::vkgl::CompiledProgram reference;
    openrac::vkgl::CompiledProgram variant;
    std::string error;

    CHECK(
        openrac::vkgl::compile_program(spec.vertex, spec.fragment, reference, error, spec.compute)
    );
    CHECK(
        openrac::vkgl::compile_program(
            specialise(spec.vertex, spec),
            specialise(spec.fragment, spec),
            variant,
            error,
            specialise(spec.compute, spec)
        )
    );
    const auto& a = spec.compute.empty() ? reference.fragment : reference.compute;
    const auto& b = spec.compute.empty() ? variant.fragment : variant.compute;

    std::printf(
        "%s SPIR-V words: %zu -> %zu; conditional branches: %u -> %u\n",
        spec.name,
        a.size(),
        b.size(),
        conditional_branches(a),
        conditional_branches(b)
    );
    CHECK(conditional_branches(b) < conditional_branches(a));

    // Each fixed control is a constant now, no longer a uniform.
    for (const auto& control : spec.controls) {
        CHECK(
            std::none_of(
                variant.uniforms.begin(), variant.uniforms.end(), [&](const auto& uniform) {
                    return uniform.name == control.name;
                }
            )
        );
    }

    // Print the compiler's text, so a failure shows why.
    if (!error.empty()) {
        std::fprintf(stderr, "%s\n", error.c_str());
    }

    CHECK(!b.empty() && b.size() < a.size());
}

// Checks that fixing the controls of the effect, GTAO, static world and probe tile programs
// removes branches and words from their SPIR-V.
void test_specialised_bytecode() {
    report(
        {"effect",
         openrac::renderer::shaders::effect_vert,
         openrac::renderer::shaders::direct_frag,
         "",
         {{"textured", 1}, {"distance_field", 0}, {"fog_enable", 0}, {"alpha_test", 0}},
         "#define OPENRAC_EFFECT_FIXED 1\n"}
    );
    std::string horizons(openrac::renderer::shaders::gtao_evaluate_comp);

    horizons.insert(horizons.find('\n') + 1, openrac::renderer::shaders::surface_normal_glsl);
    horizons.insert(horizons.find('\n') + 1, openrac::renderer::shaders::gtao_common_glsl);
    report(
        {"GTAO full resolution",
         "",
         "",
         horizons,
         {{"evaluation_scale", 1}, {"surface_normals_enabled", 1}},
         "#define OPENRAC_GTAO_SCALE 1\n#define OPENRAC_SURFACE_NORMALS 1\n"}
    );
    report(
        {"GTAO half resolution",
         "",
         "",
         horizons,
         {{"evaluation_scale", 2}, {"surface_normals_enabled", 1}},
         "#define OPENRAC_GTAO_SCALE 2\n#define OPENRAC_SURFACE_NORMALS 1\n"}
    );
    std::string world_fragment(openrac::scene::shaders::mesh_frag);
    constexpr std::string_view kMarker = "// OPENRAC_UPSCALED_TEXTURE_COLOURS_SOURCE";

    world_fragment.replace(
        world_fragment.find(kMarker),
        kMarker.size(),
        "vec4 sample_upscaled_texture_colours(vec2 uv) { return texture(tex_T0, uv); }\n"
    );
    report(
        {"static world alpha",
         openrac::scene::shaders::mesh_vert,
         world_fragment,
         "",
         {{"skinning", 0},
          {"metal_pass", 0},
          {"glow_pass", 0},
          {"translucent_pass", 0},
          {"effect_pass", 0},
          {"probe_effect", 0}},
         "#define OPENRAC_COLOUR_SPECIALISED 1\n#define OPENRAC_STATIC_COLOUR 1\n"}
    );
}

// Returns the names of the functions in the SPIR-V `code`, from OpName (opcode 5).
std::unordered_map<unsigned, std::string> function_names(const std::vector<std::uint32_t>& code) {
    std::unordered_map<unsigned, std::string> names;

    // First pass: the names of the functions, from OpName (opcode 5).
    for (std::size_t at = 5; at < code.size();) {
        const auto count = code[at] >> 16;
        const auto op = code[at] & 65535u;

        // A zero or overlong count ends the walk rather than reading past the code.
        if (!count || at + count > code.size()) {
            break;
        }

        // OpName carries an id and then its name as a string.
        if (op == 5 && count > 2) {
            names[code[at + 1]] = reinterpret_cast<const char*>(&code[at + 2]);
        }

        at += count;
    }

    return names;
}

// Where a walk through a function's code is: the function, and the merge block of its open loop.
struct CallWalk {
    unsigned function = 0;  // the result id of the function walked
    unsigned merge = 0;     // the merge block of the loop the walk is in, or 0
};

// Counts in `result` a call to `target` from the grid sampler or the depth helper (`depth_sample`)
// inside or outside a loop (`merge`).
void count_probe_call(
    const std::string& target, bool depth_sample, unsigned merge, std::array<unsigned, 3>& result
) {
    // A map helper call inside a loop is the cost the receiver setup moves out.
    if (merge && target.starts_with("probe_map_uv(")) {
        ++result[0];
    }

    // An octahedral call counts as inside a loop or helper, or else outside.
    if (target.starts_with("probe_oct(")) {
        ++result[depth_sample || merge ? 1 : 2];
    }
}

// Follows the instruction at `at` of `code` in `walk`, counting in `result` the helper calls
// inside the grid sampler and the depth helper.
void walk_probe_instruction(
    const std::vector<std::uint32_t>& code,
    std::size_t at,
    std::unordered_map<unsigned, std::string>& names,
    CallWalk& walk,
    std::array<unsigned, 3>& result
) {
    const auto op = code[at] & 65535u;

    // OpFunction (54) starts a function; its result id is the third word.
    if (op == 54) {
        walk.function = code[at + 2];
        walk.merge = 0;
    }

    // Depth helpers execute per corner even though their calls are in a separate function.
    const bool depth_sample = names[walk.function].starts_with("probe_depth_sample(");

    // Only calls inside the grid sampler and the depth helper count.
    if (!names[walk.function].starts_with("sample_probe_sparse(") && !depth_sample) {
        return;
    }

    // OpLoopMerge (246) opens a loop; its merge block closes it.
    if (op == 246) {
        walk.merge = code[at + 1];
    }

    // OpLabel (248) of the merge block is where the loop ends.
    if (op == 248 && code[at + 1] == walk.merge) {
        walk.merge = 0;
    }

    // OpFunctionCall (57): its callee id is the fourth word.
    if (op == 57) {
        count_probe_call(names[code[at + 3]], depth_sample, walk.merge, result);
    }
}

// Returns the map helper calls inside a loop, and the octahedral calls inside a loop or helper and
// outside one, of the grid sampler and the depth helper in the SPIR-V `code`.
std::array<unsigned, 3> calls(const std::vector<std::uint32_t>& code) {
    auto names = function_names(code);
    std::array<unsigned, 3> result{};
    CallWalk walk;

    // Second pass: the helper calls inside the grid sampler and the depth helper.
    for (std::size_t at = 5; at < code.size();) {
        const auto count = code[at] >> 16;

        // A zero or overlong count ends the walk rather than reading past the code.
        if (!count || at + count > code.size()) {
            break;
        }

        walk_probe_instruction(code, at, names, walk, result);
        at += count;
    }

    return result;
}

// Frontend call placement, before the vendor driver's own loop optimisations.
void test_probe_call_placement() {
    const std::string probe_fixture = "#version 430 core\n#define OPENRAC_PROBE_PIXEL ivec2(-1)\n"
                                      + std::string(openrac::lighting::shaders::probes_glsl)
                                      + R"(layout(local_size_x=1) in;
layout(std430,binding=0) buffer Output { vec4 sample_result[]; };
uniform vec3 receiver_position,receiver_normal;
void main(){vec3 light;
bool valid=sample_probe_sparse(receiver_position,receiver_normal,vec3(0,0,.02),light);
sample_result[0]=vec4(light,valid?1.:0.);})";
    openrac::vkgl::CompiledProgram prepared_probe;
    std::string probe_error;
    CHECK(
        openrac::vkgl::compiler_detail::compile_compute_for_analysis(
            openrac::renderer::shader_precision_source(probe_fixture, false),
            prepared_probe.compute,
            probe_error
        )
    );
    const auto prepared_calls = calls(prepared_probe.compute);
    CHECK(prepared_calls[0] == 0 && prepared_calls[1] == 1 && prepared_calls[2] == 1);

    // Print the compiler's text, so a failure shows why.
    if (!probe_error.empty()) {
        std::fprintf(stderr, "%s\n", probe_error.c_str());
    }
}

// On Vulkan, FP16 arithmetic runs exactly when the device and the setting allow it.
void test_fp16_capability() {
    openrac::vkgl::NativeDevice device;

    CHECK(openrac::vkgl::native_device(device));
    VkPhysicalDeviceVulkan12Features features{};
    VkPhysicalDeviceFeatures2 available{};

    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    available.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;

    available.pNext = &features;
    vkGetPhysicalDeviceFeatures2(device.physical, &available);
    CHECK(
        device.float16
        == bool(
            features.shaderFloat16
            && openrac::renderer::render_opt::enabled(
                openrac::renderer::render_opt::Opt::ShaderFloat16
            )
        )
    );
    const auto before = openrac::vkgl::submission_counters().shader_fp16_ops;

    build(
        "precision capability",
        "#version 410 core\nvoid main(){gl_Position=vec4(0,0,0,1);}",
        "#version 410 core\nuniform vec4 colour;layout(location=0) out vec4 result;"
        "void main(){mp_vec3 c=mp_vec3(colour.rgb)*mp_float(.75);"
        "result=vec4(vec3(clamp(c,mp_vec3(0),mp_vec3(1))),colour.a);}"
    );
    const auto after = openrac::vkgl::submission_counters().shader_fp16_ops;

    CHECK(device.float16 ? after > before : after == before);
    std::printf(
        "Enabled FP16 arithmetic: %d; typed SPIR-V operations: %llu\n",
        int(device.float16),
        static_cast<unsigned long long>(after - before)
    );
}
#endif

// Checks that the opaque shadow depth program builds without the texture, palette, skinning and
// material uniforms.
void test_shadow_solid() {
    namespace viewer_src = openrac::scene::shaders;
    std::string why;

    build("shadow depth", viewer_src::shadow_depth_vert, viewer_src::hero_shadow_frag);
    std::string shadow_vertex(viewer_src::shadow_depth_vert);
    std::string shadow_fragment(viewer_src::hero_shadow_frag);

    shadow_vertex.insert(shadow_vertex.find('\n') + 1, "#define OPENRAC_SHADOW_SOLID 1\n");
    shadow_fragment.insert(shadow_fragment.find('\n') + 1, "#define OPENRAC_SHADOW_SOLID 1\n");
    Shader shadow_solid;

    CHECK(shadow_solid.build("opaque shadow depth", shadow_vertex, shadow_fragment, why));
    CHECK(shadow_solid.uniform("view_projection") >= 0);
    CHECK(shadow_solid.uniform("tex_T0") == -1);
    CHECK(shadow_solid.uniform("palette_texture") == -1);
    CHECK(shadow_solid.uniform("skinning") == -1);
    CHECK(shadow_solid.uniform("material_colour") == -1);
    shadow_solid.release();
}

// Checks that an invalid program names its stage and error, then builds every standalone program.
void test_standalone_programs() {
    namespace renderer_src = openrac::renderer::shaders;
    namespace viewer_src = openrac::scene::shaders;
    std::string why;
    Shader invalid;

    CHECK(!invalid.build(
        "invalid vertex",
        "#version 410 core\nvoid main() { gl_Position = missing_position; }\n",
        renderer_src::direct_frag,
        why
    ));
    CHECK(contains(why, "invalid vertex: vertex shader:"));
    CHECK(contains(why, "missing_position"));
    build("direct", renderer_src::direct_vert, renderer_src::direct_frag);
    build("effect", renderer_src::effect_vert, renderer_src::direct_frag);
    const std::string mesh_fragment = openrac::lighting::probe_mesh_fragment(viewer_src::mesh_frag);

    build("mesh", viewer_src::mesh_vert, mesh_fragment.c_str());

    // The shadow programs are only there where enhanced rendering can run.
    if (openrac::gl::enhanced_rendering_available()) {
        test_shadow_solid();
    }

    // The static layers' opaque pass (scene/level_renderer.cpp, m_solid).
    std::string solid(mesh_fragment);

    solid.insert(solid.find('\n') + 1, "#define OPENRAC_SOLID 1\n");
    build("mesh (solid)", viewer_src::mesh_vert, solid.c_str());
    build("sky", viewer_src::sky_vert, viewer_src::sky_frag);
}

}  // namespace

// Checks the constant pass and the bytecode of fixed programs, then builds every standalone program
// on the test's context.
int main() {
    test_trace_snapshot();
    test_translation();
    test_shader_constants();
#ifdef OPENRAC_VULKAN
    test_specialised_bytecode();
    test_probe_call_placement();
#endif
    openrac::test::GlContext context;
    std::string why;

    // Without a context nothing can be built, so the test is skipped unless it already failed.
    if (!context.open(why)) {
        std::printf("SKIP: no OpenGL context: %s\n", why.c_str());
        return openrac::test::failures() == 0 ? openrac::test::kSkip : openrac::test::result();
    }
#ifdef OPENRAC_VULKAN
    // On Vulkan, FP16 arithmetic runs exactly when the device and the setting allow it.
    if (openrac::gl::is_vulkan()) {
        test_fp16_capability();
        test_terrain_morph();
    }
#endif
    test_standalone_programs();
    test_multisampled();

    return openrac::test::result();
}
