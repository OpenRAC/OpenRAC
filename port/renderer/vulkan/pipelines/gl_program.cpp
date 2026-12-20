// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// GL shader/program ownership, driver linking and reflected default-block uniform writes.
// The dispatch table and internal blits use the private gl_program.h entry points.

#include "renderer/vulkan/pipelines/gl_program.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <format>
#include <iterator>
#include <regex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
#include <volk.h>

#include "renderer/gl/shader_modes.h"
#include "renderer/settings/render_opt.h"
#include "renderer/vulkan/pipelines/clamped_shader_source.h"
#include "renderer/vulkan/pipelines/draw_uniform_source.h"
#include "renderer/vulkan/pipelines/material_shader_sources.h"
#include "renderer/vulkan/pipelines/mode_shader_sources.h"
#include "renderer/vulkan/pipelines/shader_compiler.h"
#include "renderer/vulkan/pipelines/spirv_bindings.h"
#include "renderer/vulkan/vkgl_internal.h"
#include "renderer/world/gl_world.h"

namespace openrac::vkgl::detail {

using namespace openrac::gl;

// Creates an owned stage whose source is supplied through the GL table.
GLuint OPENRAC_GLAPI create_shader(GLenum type) {
    const GLuint name = g->shaders.add();

    g->shaders.find(name)->type = type;
    return name;
}

// Keeps stage text until program linking compiles the complete interface.
void OPENRAC_GLAPI
shader_source(GLuint name, GLsizei count, const GLchar* const* strings, const GLint* lengths) {
    Shader* sh = g->shaders.find(name);

    // GL ignores a source call for a name that is not a shader.
    if (sh == nullptr) {
        return;
    }

    sh->source.clear();

    // Join the strings into one source, as glShaderSource does.
    for (GLsizei i = 0; i < count; ++i) {
        // A non-negative length bounds the string; otherwise it ends at its zero byte.
        if (lengths != nullptr && lengths[i] >= 0) {
            sh->source.append(strings[i], static_cast<std::size_t>(lengths[i]));
        } else {
            sh->source.append(strings[i]);
        }
    }
}

// Checks one stage and retains diagnostics for GL shader queries.
void OPENRAC_GLAPI compile_shader(GLuint name) {
    // An unknown name compiles nothing.
    if (Shader* sh = g->shaders.find(name)) {
        sh->log.clear();
        sh->compiled = sh->type == GL_COMPUTE_SHADER
                           ? check_compute_stage(sh->source, sh->log)
                           : check_stage(sh->type == GL_VERTEX_SHADER, sh->source, sh->log);
    }
}

namespace {

// Truncates diagnostics while preserving the GL-required trailing terminator.
void write_log(const std::string& log, GLsizei size, GLsizei* length, GLchar* out) {
    const GLsizei n = size > 0 ? std::min<GLsizei>(size - 1, static_cast<GLsizei>(log.size())) : 0;

    // Copy only when there is a buffer with room for at least the terminator.
    if (out != nullptr && size > 0) {
        std::memcpy(out, log.data(), static_cast<std::size_t>(n));
        out[n] = '\0';
    }

    // The length written leaves out the terminator.
    if (length != nullptr) {
        *length = n;
    }
}

}  // namespace

// Reports stage compilation status and diagnostic length.
void OPENRAC_GLAPI get_shader_iv(GLuint name, GLenum what, GLint* out) {
    const Shader* sh = g->shaders.find(name);

    *out = 0;

    // A name that is not a shader reports 0.
    if (sh == nullptr) {
        return;
    }

    // Answer the GL query asked for.
    if (what == GL_COMPILE_STATUS) {
        *out = sh->compiled ? GL_TRUE : GL_FALSE;
    } else if (what == GL_INFO_LOG_LENGTH) {
        *out = sh->log.empty() ? 0 : static_cast<GLint>(sh->log.size() + 1);
    }
}

// Copies stage diagnostics into the caller's bounded GL buffer.
void OPENRAC_GLAPI get_shader_info_log(GLuint name, GLsizei size, GLsizei* length, GLchar* log) {
    const Shader* sh = g->shaders.find(name);

    write_log(sh != nullptr ? sh->log : std::string(), size, length, log);
}

// Releases the stage text after its owning program has linked.
void OPENRAC_GLAPI delete_shader(GLuint name) {
    g->shaders.erase(name);
}

// Creates an owned program before attaching its stages.
GLuint OPENRAC_GLAPI create_program() {
    return g->programs.add();
}

// Associates an existing stage with the program that will link it.
void OPENRAC_GLAPI attach_shader(GLuint program, GLuint shader) {
    // Attaching to a name that is not a program does nothing.
    if (Program* p = g->programs.find(program)) {
        p->shaders.push_back(shader);
    }
}

// Accepts GL attribute bindings; shaders supply explicit locations.
void OPENRAC_GLAPI bind_attrib_location(GLuint, GLuint, const GLchar*) {
    // The renderer's shaders give their inputs locations of their own.
}

namespace {

// Leaves a readable program log when the driver cannot create one of its objects.
bool link_step(Program& program, VkResult result, const char* operation) {
    // A failed step must not feed null handles to subsequent Vulkan calls.
    if (!check(result, operation)) {
        program.log = std::format("vulkan: {} failed ({})", operation, int(result));
        return false;
    }

    return true;
}

// Makes one stage; partial programs retain ownership until relink or deletion.
VkShaderModule module_of(Program& program, const std::vector<std::uint32_t>& code) {
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};

    info.codeSize = code.size() * sizeof(std::uint32_t);
    info.pCode = code.data();
    VkShaderModule module = VK_NULL_HANDLE;

    // A module that fails to create is reported in the program's link log.
    if (!link_step(
            program, vkCreateShaderModule(g->device, &info, nullptr, &module), "a shader module"
        )) {
        return VK_NULL_HANDLE;
    }

    return module;
}

// Appends CPU-only mode values after the GPU uniforms and optional draw integer.
// GL locations keep their names; the shader reads only the pipeline's specialisation constants.
void place_modes(Program& p, const std::vector<std::string>& names) {
    p.modes.assign(names.size(), Program::Mode{});
    const std::size_t start = p.gpu_materials
                                  ? p.material_start + kMaterialBytes
                                  : static_cast<unsigned>(std::max(p.compiled.default_size, 0))
                                        + (p.draw_uniform_offset >= 0 ? sizeof(std::int32_t) : 0u);

    // Constants have no reflected UBO entry, so their GL locations belong to the CPU shadow.
    for (std::size_t n = 0; n < names.size(); ++n) {
        ProgramUniform uniform;

        uniform.name = names[n];
        uniform.gl_type = GL_INT;
        uniform.offset = static_cast<int>(start + n * sizeof(std::int32_t));
        p.modes[n].offset = uniform.offset;
        p.compiled.uniforms.push_back(std::move(uniform));
    }
}

// The loose int uniform an ordinary graphics program marks for the draw's push constant; null
// when the program, the option or the uniform does not allow it.
const ProgramUniform* marked_draw_uniform(const Program& p, const std::string& vertex) {
    // Only ordinary graphics programs with the marker and the option on take the push constant.
    if (p.gpu_materials || p.compiled.fallback != GraphicsFallback::None
        || !p.compiled.compute.empty()
        || vertex.find("#define OPENRAC_DRAW_INT") == std::string::npos
        || !renderer::render_opt::enabled(renderer::render_opt::Opt::VkDrawUniform)) {
        return nullptr;
    }

    const std::string name = shader_transforms::draw_uniform_name(vertex);

    // A marker with no name names no uniform.
    if (name.empty()) {
        return nullptr;
    }

    const auto uniform =
        std::find_if(p.compiled.uniforms.begin(), p.compiled.uniforms.end(), [&](const auto& u) {
            return u.name == name;
        });

    // Only a single loose int uniform fits the 4-byte push constant.
    if (uniform == p.compiled.uniforms.end() || uniform->sampler || uniform->gl_type != GL_INT
        || uniform->array_size != 1) {
        return nullptr;
    }

    return &*uniform;
}

// Takes `compiled`, the program compiled with `uniform` moved out of its default block, into `p`
// with the uniform at the end of the default block, unless another stage still reads it loose.
void adopt_draw_uniform(Program& p, CompiledProgram& compiled, ProgramUniform draw) {
    // The uniform must be gone from the default block once moved to the push constant.
    if (std::any_of(compiled.uniforms.begin(), compiled.uniforms.end(), [&](const auto& u) {
            return u.name == draw.name;
        })) {
        return;  // A surviving loose uniform means another stage also uses this name.
    }

    draw.offset = std::max(compiled.default_size, 0);
    p.draw_uniform_offset = draw.offset;
    compiled.uniforms.push_back(std::move(draw));
    std::erase_if(compiled.blocks, [](const auto& b) { return b.name == "OpenracDrawInt"; });
    p.compiled = std::move(compiled);
}

// An explicit source marker opts one scalar int into the ordinary graphics draw's push constant.
// No shader arithmetic changes; unmarked, compute and native material programs keep their layouts.
void separate_draw_uniform(Program& p, const std::string& vertex, const std::string& fragment) {
    p.draw_uniform_offset = -1;
    const ProgramUniform* uniform = marked_draw_uniform(p, vertex);

    // No uniform to move.
    if (uniform == nullptr) {
        return;
    }

    const auto source = shader_transforms::draw_uniform_source(vertex, fragment, uniform->name);

    // The shaders do not meet the conditions for moving the uniform.
    if (!source) {
        return;
    }

    CompiledProgram compiled;
    std::string error;

    // If the moved version does not compile, the original program is kept.
    if (!compile_program(*source, fragment, compiled, error)) {
        return;  // An optional optimisation never prevents the original program from linking.
    }

    // A fallback program keeps the compile error for the link log.
    if (compiled.fallback != GraphicsFallback::None && !error.empty()) {
        p.log = std::move(error);
    }

    // A fullscreen fallback is used as it is.
    if (compiled.fallback == GraphicsFallback::Fullscreen) {
        p.compiled = std::move(compiled);
        return;
    }

    adopt_draw_uniform(p, compiled, *uniform);
}

// Keeps successfully created modules owned by the program until deletion or relinking.
bool make_program_modules(Program& program) {
    const auto& compiled = program.compiled;

    // Compute programs have no graphics stages.
    if (!compiled.compute.empty()) {
        program.compute = module_of(program, compiled.compute);
        return program.compute != VK_NULL_HANDLE;
    }

    program.vertex = module_of(program, compiled.vertex);

    // The fragment module cannot rescue a failed vertex stage.
    if (!program.vertex) {
        return false;
    }

    program.fragment = module_of(program, compiled.fragment);

    return program.fragment != VK_NULL_HANDLE;
}

// Each binding is visible only to the stages that declare it. Vulkan counts a binding against
// every stage it names, so naming all stages put MoltenVK's mesh shader at 19 samplers for one
// stage, over its limit of 16, though its fragment stage uses 16 and its vertex stage 4.
std::unordered_map<std::uint32_t, VkShaderStageFlags> binding_stages(const CompiledProgram& c) {
    std::unordered_map<std::uint32_t, VkShaderStageFlags> stages;

    const std::pair<const std::vector<std::uint32_t>*, VkShaderStageFlagBits> modules[] =
        {{&c.vertex, VK_SHADER_STAGE_VERTEX_BIT},
         {&c.fragment, VK_SHADER_STAGE_FRAGMENT_BIT},
         {&c.compute, VK_SHADER_STAGE_COMPUTE_BIT}};

    // Gather, for each set 0 binding, the stages that read it.
    for (const auto& [code, stage] : modules) {
        // Each binding of this stage adds this stage to its mask.
        for (const std::uint32_t binding : spirv_set0_bindings(*code)) {
            stages[binding] |= stage;
        }
    }

    return stages;
}

// Reflects the program's complete descriptor interface before creating its layouts.
std::vector<VkDescriptorSetLayoutBinding> program_bindings(Program& program) {
    const auto& c = program.compiled;
    const auto stages = binding_stages(c);
    std::vector<VkDescriptorSetLayoutBinding> bindings;

    auto add = [&](int binding, VkDescriptorType type) {
        // A negative binding is a resource no stage uses.
        if (binding < 0) {
            return;
        }

        const auto found = stages.find(static_cast<std::uint32_t>(binding));
        // A binding no module declares (never expected) keeps the old all-stage visibility.
        const VkShaderStageFlags flags = found != stages.end() ? found->second
                                                               : VK_SHADER_STAGE_VERTEX_BIT
                                                                     | VK_SHADER_STAGE_FRAGMENT_BIT
                                                                     | VK_SHADER_STAGE_COMPUTE_BIT;
        bindings.push_back({static_cast<std::uint32_t>(binding), type, 1, flags, nullptr});
    };
    program.dynamic_uniforms = c.default_binding >= 0 && reuse_uniforms();
    add(c.default_binding,
        program.dynamic_uniforms ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC
                                 : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);

    // Each uniform block takes a uniform buffer.
    for (const ProgramBlock& b : c.blocks) {
        add(b.binding, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    }

    // Each storage block takes a storage buffer.
    for (const auto& b : c.storage) {
        add(b.binding, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    }

    // Each bound sampler takes a texel buffer or an image sampler.
    for (const ProgramUniform& u : c.uniforms) {
        // Samplers with no binding are not used by any stage.
        if (u.sampler && u.binding >= 0) {
            add(u.binding,
                u.kind == SamplerKind::Buffer ? VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER
                                              : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
        }
    }

    // Program reuse compares all bindings, so they are kept when it can happen.
    if (g->test_program_reuse || keeps_programs()) {
        program.test_layout_bindings = bindings;
    }

    return bindings;
}

// Warns at each link when a stage still names more samplers than the device allows; past
// the limit, Vulkan's behaviour is undefined (MoltenVK allows 16 per stage).
void check_sampler_limit(const std::vector<VkDescriptorSetLayoutBinding>& bindings) {
    const std::uint32_t limit = g->properties.limits.maxPerStageDescriptorSamplers;

    // Check each stage on its own, as the limit is per stage.
    for (const VkShaderStageFlagBits stage :
         {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_COMPUTE_BIT}) {
        const auto count = std::count_if(bindings.begin(), bindings.end(), [&](const auto& b) {
            return (b.stageFlags & stage) != 0
                   && b.descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        });

        // Over the limit only warns; the program is still built.
        if (static_cast<std::uint32_t>(count) > limit) {
            log::warn(
                "vulkan: a program's stage {:#x} uses {} samplers, over the device's {}",
                static_cast<unsigned>(stage),
                count,
                limit
            );
        }
    }
}

// A failed descriptor layout must never be passed into pipeline layout creation.
bool make_program_layouts(Program& program) {
    const auto bindings = program_bindings(program);

    check_sampler_limit(bindings);
    VkDescriptorSetLayoutCreateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};

    set_info.bindingCount = static_cast<std::uint32_t>(bindings.size());
    set_info.pBindings = bindings.data();

    // A layout that fails to create is reported in the program's link log.
    if (!link_step(
            program,
            vkCreateDescriptorSetLayout(g->device, &set_info, nullptr, &program.set_layout),
            "a descriptor set layout"
        )) {
        return false;
    }

    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    const VkDescriptorSetLayout layouts[] = {program.set_layout, g->material_layout};
    const VkPushConstantRange draw_push{VK_SHADER_STAGE_VERTEX_BIT, 0, 4};

    layout_info.setLayoutCount = program.gpu_materials ? 2u : 1u;
    layout_info.pSetLayouts = layouts;

    // Material programs and moved draw uniforms read the 4-byte push constant.
    if (program.gpu_materials || program.draw_uniform_offset >= 0) {
        layout_info.pushConstantRangeCount = 1;
        layout_info.pPushConstantRanges = &draw_push;
    }

    // A layout that fails to create is reported in the program's link log.
    if (!link_step(
            program,
            vkCreatePipelineLayout(g->device, &layout_info, nullptr, &program.layout),
            "a pipeline layout"
        )) {
        return false;
    }

    return true;
}

// Lists the samplers a draw resolves: the ones with a binding, and the ones moved into the
// material array (binding -2).
void list_program_samplers(Program& program) {
    const auto& uniforms = program.compiled.uniforms;

    program.bound_samplers.clear();
    program.material_samplers.clear();

    // Each sampler goes to the list its binding puts it in.
    for (std::size_t i = 0; i < uniforms.size(); ++i) {
        const auto& u = uniforms[i];

        // Samplers with no binding are not used by the shader.
        if (!u.sampler) {
            continue;
        }

        const auto index = static_cast<std::uint32_t>(i);

        // A bound sampler, or one of the material array's.
        if (u.binding >= 0) {
            program.bound_samplers.push_back(index);
        } else if (u.binding == shader_transforms::kMaterialSamplerBinding) {
            const auto& names = shader_transforms::kMaterialSamplers;
            const auto slot = std::ranges::find(names, u.name);

            program.material_samplers.push_back(
                {index, static_cast<std::uint32_t>(slot - names.begin())}
            );
        }
    }
}

// Sets the program's GL uniforms to zero, as GL's start, and forgets its descriptor sets: a relink
// keeps nothing, as GL's does.
void reset_program_uniforms(Program& program) {
    const auto& c = program.compiled;

    const auto upscaled_ready =
        std::ranges::find(c.uniforms, "upscaled_texture_colours_ready", &ProgramUniform::name);
    program.upscaled_colours_ready_offset =
        upscaled_ready != c.uniforms.end() && upscaled_ready->gl_type == gl::GL_INT
            ? upscaled_ready->offset
            : -1;
    // Uniforms start at zero, as GL's do; a relink keeps nothing, as GL's does.
    program.uniforms.assign(
        (program.gpu_materials ? program.material_start + kMaterialBytes
                               : static_cast<unsigned>(std::max(c.default_size, 0))
                                     + (program.draw_uniform_offset >= 0 ? 4u : 0u))
            + program.modes.size() * sizeof(std::int32_t),
        0
    );
    program.units.assign(c.uniforms.size(), 0);
    list_program_samplers(program);
    program.block_bindings.assign(c.blocks.size(), 0);
    program.uniforms_dirty = true;
    program.last_set = VK_NULL_HANDLE;
    program.last_key.clear();
    program.descriptor_sets.clear();
}

// Makes a compute program's pipeline, once, at link time. False, with the link log written, when
// the pipeline cannot be made.
bool make_compute_pipeline(Program& program) {
    // Only a compute program without its pipeline yet needs one.
    if (!program.compute || program.compute_pipeline) {
        return true;
    }

    VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};

    info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.module = program.compute;
    info.stage.pName = "main";
    info.layout = program.layout;

    // With pipeline stats on, the driver keeps the statistics for the log.
    if (g->pipeline_stats) {
        info.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
    }

    // A pipeline that fails to create is reported in the program's link log.
    if (!link_step(
            program,
            timed_pipeline_creation([&] {
                return vkCreateComputePipelines(
                    g->device, g->pipeline_cache, 1, &info, nullptr, &program.compute_pipeline
                );
            }),
            "a compute pipeline"
        )) {
        return false;
    }

    count_pipeline();

    // With pipeline stats on, the new pipeline's statistics are logged.
    if (g->pipeline_stats) {
        log_executable_statistics(
            program.compute_pipeline, std::format("compute program {}", program.serial)
        );
    }

    return true;
}

// Initialises GL uniforms and creates the compute pipeline after every prerequisite exists.
bool finish_program_link(Program& program) {
    reset_program_uniforms(program);

    // A pipeline that fails to create leaves the program unlinked.
    if (!make_compute_pipeline(program)) {
        return false;
    }

    program.linked =
        program.layout && ((program.vertex && program.fragment) || program.compute_pipeline);

    return program.linked;
}

// Whether two links of a program give its stages the same resources at the same places, so that
// one's fragment module can stand in for the other's in the same pipeline layout.
bool same_layout(const Program& a, const Program& b) {
    const CompiledProgram& x = a.compiled;
    const CompiledProgram& y = b.compiled;

    const auto same_uniform = [](const ProgramUniform& u, const ProgramUniform& v) {
        return u.name == v.name && u.gl_type == v.gl_type && u.offset == v.offset
               && u.array_size == v.array_size && u.array_stride == v.array_stride
               && u.sampler == v.sampler && u.binding == v.binding && u.kind == v.kind;
    };
    const auto same_block = [](const ProgramBlock& u, const ProgramBlock& v) {
        return u.name == v.name && u.binding == v.binding && u.size == v.size;
    };
    return a.gpu_materials == b.gpu_materials && a.draw_uniform_offset == b.draw_uniform_offset
           && x.default_binding == y.default_binding && x.default_size == y.default_size
           && std::equal(
               x.uniforms.begin(),
               x.uniforms.end(),
               y.uniforms.begin(),
               y.uniforms.end(),
               same_uniform
           )
           && std::equal(
               x.blocks.begin(), x.blocks.end(), y.blocks.begin(), y.blocks.end(), same_block
           )
           && std::equal(
               x.storage.begin(), x.storage.end(), y.storage.begin(), y.storage.end(), same_block
           );
}

}  // namespace

// Outside the anonymous namespace: vkgl_pipelines.cpp asks for it (vkgl_internal.h).
VkShaderModule clamped_fragment(Program& p) {
    // The clamped variant is built at most once per program, even when it fails.
    if (p.clamped_tried) {
        return p.fragment_clamped;
    }

    p.clamped_tried = true;
    p.clamped_half_precision =
        g->shader_float16
        && renderer::render_opt::enabled(renderer::render_opt::Opt::ShaderFloat16);
    const auto clamped_source = shader_transforms::clamped_fragment_source(p.fragment_source);

    // A source with no colour output cannot be clamped.
    if (!clamped_source) {
        log::warn("vulkan: a program's colour cannot be clamped (no colour output found)");
        return VK_NULL_HANDLE;
    }

    const auto& fs = *clamped_source;
    // Linked as link_program links it, so that its resources land where the program's are.
    Program variant;
    std::string error;

    // The clamped source compiles and links like the program, or the draw stays unclamped.
    if (!compile_program(p.vertex_source, fs, variant.compiled, error)
        || !material_program(variant, p.vertex_source, fs)) {
        log::warn("vulkan: a program's colour cannot be clamped: {}", error);
        return VK_NULL_HANDLE;
    }

    // The checkerboard fragment reads no resources and can use this program's existing layout.
    if (variant.compiled.fallback != GraphicsFallback::None) {
        p.fragment_clamped = module_of(variant, variant.compiled.fragment);
        return p.fragment_clamped;
    }

    separate_draw_uniform(variant, p.vertex_source, fs);
    std::vector<std::string> modes;
    const auto first_mode = p.compiled.uniforms.end() - static_cast<std::ptrdiff_t>(p.modes.size());

    // The clamped module shares the original program's CPU-only feature locations.
    for (auto uniform = first_mode; uniform != p.compiled.uniforms.end(); ++uniform) {
        modes.push_back(uniform->name);
    }

    place_modes(variant, modes);

    // The clamped module must bind its resources where the program's own layout has them.
    if (!same_layout(variant, p)) {
        log::warn("vulkan: a program's clamped colour stage has another layout; drawn unclamped");
        return VK_NULL_HANDLE;
    }

    p.fragment_clamped = module_of(variant, variant.compiled.fragment);

    return p.fragment_clamped;
}

namespace {

// The sources of a program's attached stages; a stage not attached is empty.
struct AttachedSources {
    std::string vertex;    // The vertex stage's source.
    std::string fragment;  // The fragment stage's source.
    std::string compute;   // The compute stage's source.
};

// Returns the sources of the stages attached to `p`; a later stage of a kind replaces an earlier.
AttachedSources attached_sources(const Program& p) {
    AttachedSources out;

    // Collect the source of each attached stage.
    for (const GLuint s : p.shaders) {
        // Names of deleted shaders are skipped.
        if (const Shader* sh = g->shaders.find(s)) {
            // The attached stage determines which source the compiler receives.
            switch (sh->type) {
                case GL_VERTEX_SHADER:
                    out.vertex = sh->source;
                    break;
                case GL_COMPUTE_SHADER:
                    out.compute = sh->source;
                    break;
                default:
                    out.fragment = sh->source;
                    break;
            }
        }
    }

    return out;
}

// Compiles the program's stages into `p->compiled`, a graphics program's with its feature modes
// made specialisation constants: `vs` and `fs` then hold the specialised sources and `modes` the
// modes' names. False, with the link log written, when it does not compile.
bool compile_stages(
    Program* p,
    std::string& vs,
    std::string& fs,
    const std::string& cs,
    std::vector<std::string>& modes
) {
    // Feature modes apply to graphics programs only.
    if (cs.empty()) {
        auto with_modes = shader_transforms::mode_sources(vs, fs, material_enabled());

        // Invalid declarations have no generic shader fallback.
        if (!with_modes.error.empty()) {
            p->log = std::move(with_modes.error);
            return false;
        }

        // Programs without feature modes have one concrete shader variant.
        if (!with_modes.names.empty()) {
            // A driver must never receive an unspecialised replacement after a link error.
            if (!compile_program(with_modes.vertex, with_modes.fragment, p->compiled, p->log)) {
                return false;
            }

            vs = std::move(with_modes.vertex);
            fs = std::move(with_modes.fragment);
            modes = std::move(with_modes.names);
        }
    }

    // A program with no modes compiles its sources as they are.
    if (modes.empty() && !compile_program(vs, fs, p->compiled, p->log, cs)) {
        return false;
    }

    return true;
}

// Logs a compute program for the pipeline statistics' lines (OPENRAC_VK_PIPELINE_STATS), named by
// its first comment line past the licence header.
void log_compute_program(const Program* p, const std::string& cs) {
    // A compute program by its first comment line past the licence header.
    auto comment = cs.find("\n//");

    // Skip the licence header's comment lines.
    while (comment != std::string::npos
           && (cs.compare(comment + 1, 7, "// SPDX") == 0
               || cs.compare(comment + 1, 12, "// Copyright") == 0)) {
        comment = cs.find("\n//", comment + 1);
    }

    const auto line_end = comment == std::string::npos ? comment : cs.find('\n', comment + 1);

    log::info(
        "vulkan: pipeline stats compute program {} {} bytes: {}",
        p->serial,
        cs.size(),
        comment == std::string::npos
            ? std::string_view()
            : std::string_view(cs).substr(comment + 1, line_end - comment - 1)
    );
}

// Logs a graphics program for the pipeline statistics' lines, named by its defines and modes.
void log_graphics_program(
    const Program* p, const std::string& fs, const std::vector<std::string>& modes
) {
    std::string defines;

    // List each OPENRAC_ define of the fragment source by name.
    for (std::size_t at = fs.find("#define OPENRAC_"); at != std::string::npos;
         at = fs.find("#define OPENRAC_", at + 1)) {
        defines += ' ';
        defines += fs.substr(at + 8, fs.find_first_of(" \n", at + 8) - (at + 8));
    }

    std::string names;

    // Join the mode names with commas.
    for (const auto& mode_name : modes) {
        names += names.empty() ? mode_name : "," + mode_name;
    }

    log::info(
        "vulkan: pipeline stats program {} fragment {} bytes, modes [{}], defines:{}",
        p->serial,
        fs.size(),
        names,
        defines
    );
}

// Logs the program for the pipeline statistics' lines, by its compute or fragment source.
void log_program(
    const Program* p,
    const std::string& fs,
    const std::string& cs,
    const std::vector<std::string>& modes
) {
    // A compute program by its comment, a graphics program by its defines and modes.
    if (!cs.empty()) {
        log_compute_program(p, cs);
    } else {
        log_graphics_program(p, fs, modes);
    }
}

// Starts a link of `p`: a relink frees the objects of its last link first, and the program gets
// a new serial with no log and no modes.
void start_link(Program& p) {
    // Relinking frees the objects of the program's last link first.
    if (p.serial != 0) {
        release_program(p);
    }

    p.log.clear();
    p.linked = false;
    p.serial = ++g->program_serial;
    p.modes.clear();
}

}  // namespace

// Builds the executable only after every driver prerequisite succeeds.
void OPENRAC_GLAPI link_program(GLuint name) {
    Program* p = g->programs.find(name);

    // Linking a name that is not a program does nothing.
    if (p == nullptr) {
        return;
    }

    AttachedSources sources = attached_sources(*p);
    std::string& vs = sources.vertex;
    std::string& fs = sources.fragment;
    const std::string& cs = sources.compute;

    start_link(*p);
    // Feature modes are mandatory variants; a compile error is reported through the link log.
    std::vector<std::string> modes;

    // A program that does not compile stays unlinked.
    if (!compile_stages(p, vs, fs, cs, modes)) {
        return;
    }

    // Kept for the clamped fragment stage an HDR frame may ask for (clamped_fragment).
    if (cs.empty()) {
        p->vertex_source = vs;
        p->fragment_source = fs;
    }

    // Material programs get their material inputs; a failure leaves the program unlinked.
    if (!material_program(*p, vs, fs)) {
        return;
    }

    separate_draw_uniform(*p, vs, fs);
    place_modes(*p, modes);
    p->key_modes_stale = true;

    // Descriptor mode is part of compatibility even when the same SPIR-V is used.
    if (g->test_program_reuse || keeps_programs()) {
        (void)program_bindings(*p);
    }

    const bool reused = reuse_test_program(*p);

    // Partial driver objects stay owned, but cannot become a linked executable.
    if ((!reused && (!make_program_modules(*p) || !make_program_layouts(*p)))
        || !finish_program_link(*p)) {
        return;
    }

    // With pipeline stats on, the program is named for their lines (OPENRAC_VK_PIPELINE_STATS).
    if (g->pipeline_stats) {
        log_program(p, fs, cs, modes);
    }

    // A test's retained objects already own the graphics pipelines; fresh links keep normal
    // prewarming, and the game's kept ones queue what they still miss.
    if (!reused || keeps_programs()) {
        prewarm_program(*p);
    }
}

// Reports link status and diagnostic length through the GL table.
void OPENRAC_GLAPI get_program_iv(GLuint name, GLenum what, GLint* out) {
    const Program* p = g->programs.find(name);

    *out = 0;

    // A name that is not a program reports 0.
    if (p == nullptr) {
        return;
    }

    // Answer the GL query asked for.
    if (what == GL_LINK_STATUS) {
        *out = p->linked ? GL_TRUE : GL_FALSE;
    } else if (what == GL_INFO_LOG_LENGTH) {
        *out = p->log.empty() ? 0 : static_cast<GLint>(p->log.size() + 1);
    } else if (what == kGlActiveUniforms) {
        *out = 0;  // not listed (gl_stats' uniform listing and shader reloading are GL's alone)
    }
}

// Copies link diagnostics into the caller's bounded GL buffer.
void OPENRAC_GLAPI get_program_info_log(GLuint name, GLsizei size, GLsizei* length, GLchar* log) {
    const Program* p = g->programs.find(name);

    write_log(p != nullptr ? p->log : std::string(), size, length, log);
}

// Retires linked resources after the frames that can reference them.
void OPENRAC_GLAPI delete_program(GLuint name) {
    auto it = g->programs.objects.find(name);

    // GL ignores deleting a name that is not a program.
    if (it == g->programs.objects.end()) {
        return;
    }

    // A linked program hands its objects to the retire queue.
    if (it->second.serial != 0) {
        release_program(it->second);
    }

    g->programs.erase(name);

    // Deleting the bound program unbinds it.
    if (g->state.program == name) {
        g->state.program = 0;
    }
}

// Selects the program that subsequent draws and uniform writes consume.
void OPENRAC_GLAPI use_program(GLuint name) {
    g->state.program = name;
}

namespace {

// A uniform's location: its entry in the program's list, and the element of an array.
constexpr int kElementBits = 12;

}  // namespace

// Encodes the reflected uniform and array element in a GL location.
GLint OPENRAC_GLAPI get_uniform_location(GLuint program, const GLchar* name) {
    const Program* p = g->programs.find(program);

    // Only a linked program has uniform locations.
    if (p == nullptr || !p->linked || name == nullptr) {
        return -1;
    }

    std::string_view n(name);
    int element = 0;

    // `name[n]` asks for element n of an array.
    if (const std::size_t bracket = n.find('['); bracket != std::string_view::npos) {
        element = std::atoi(std::string(n.substr(bracket + 1)).c_str());
        n = n.substr(0, bracket);
    }

    const auto& list = p->compiled.uniforms;

    // A location packs the uniform's index above kElementBits and the element below.
    for (std::size_t i = 0; i < list.size(); ++i) {
        // The element must be inside the array.
        if (list[i].name == n && element >= 0 && element < list[i].array_size) {
            return static_cast<GLint>(i << kElementBits | static_cast<std::size_t>(element));
        }
    }

    return -1;
}

namespace {

// Where a location's value goes in the current program's default block; null for none.
std::uint8_t* uniform_at(
    GLint location,
    int count_bytes,
    const ProgramUniform** out_uniform = nullptr,
    int* out_index = nullptr
) {
    Program* p = g->programs.find(g->state.program);

    // Writes with no linked program or to location -1 are ignored, as GL does.
    if (p == nullptr || !p->linked || location < 0) {
        return nullptr;
    }

    const std::size_t index = static_cast<std::size_t>(location) >> kElementBits;
    const int element = location & ((1 << kElementBits) - 1);

    // A location past the uniform list is not one this program gave out.
    if (index >= p->compiled.uniforms.size()) {
        return nullptr;
    }

    const ProgramUniform& u = p->compiled.uniforms[index];

    // The caller may ask for the uniform itself.
    if (out_uniform != nullptr) {
        *out_uniform = &u;
    }

    // The caller may ask for the uniform's index.
    if (out_index != nullptr) {
        *out_index = static_cast<int>(index);
    }

    // Samplers and uniforms outside the default block have no bytes here.
    if (u.sampler || u.offset < 0) {
        return nullptr;
    }

    const std::size_t at =
        static_cast<std::size_t>(u.offset)
        + static_cast<std::size_t>(element) * static_cast<std::size_t>(u.array_stride);

    // A write past the end of the default block is dropped.
    if (at + static_cast<std::size_t>(count_bytes) > p->uniforms.size()) {
        return nullptr;
    }

    // An element past the array's end is dropped.
    if (element >= u.array_size) {
        return nullptr;
    }

    return p->uniforms.data() + at;
}

// Skips identical default-block uploads without changing float bit patterns.
void write_uniform(std::uint8_t* destination, const void* source, std::size_t bytes) {
    ++g->submission.uniform_writes;

    // Compare bytes, preserving signed zero and NaN payloads exactly.
    if (reuse_uniforms() && std::memcmp(destination, source, bytes) == 0) {
        ++g->submission.uniform_writes_skipped;
        return;
    }

    std::memcpy(destination, source, bytes);
    auto* p = g->programs.find(g->state.program);

    // A mode is a scalar integer: its pipelines' keys are worked out again.
    p->key_modes_stale = p->key_modes_stale || bytes == sizeof(std::int32_t);
    const auto offset = static_cast<std::size_t>(destination - p->uniforms.data());

    // Only writes into the default block's buffer mark it for upload; material fields and the draw
    // push constant are sent apart from it.
    if ((!p->gpu_materials || offset < p->material_start)
        && (p->draw_uniform_offset < 0 || offset < static_cast<unsigned>(p->draw_uniform_offset))) {
        p->uniforms_dirty = true;
    }
}

}  // namespace

// Writes an integer uniform or selects a sampler's texture unit.
void OPENRAC_GLAPI uniform_1i(GLint location, GLint v) {
    const ProgramUniform* u = nullptr;
    int index = -1;

    // A sampler uniform's value is its texture unit; other ints go into the default block.
    if (std::uint8_t* at = uniform_at(location, 4, &u, &index)) {
        write_uniform(at, &v, 4);
    } else if (u != nullptr && u->sampler) {
        g->programs.find(g->state.program)->units[static_cast<std::size_t>(index)] = v;
    }
}

// Writes an unsigned integer into the reflected default block.
void OPENRAC_GLAPI uniform_1ui(GLint location, GLuint v) {
    // Writes to a location with no bytes are ignored.
    if (std::uint8_t* at = uniform_at(location, 4)) {
        write_uniform(at, &v, 4);
    }
}

// Writes one float into the reflected default block.
void OPENRAC_GLAPI uniform_1f(GLint location, GLfloat v) {
    // Writes to a location with no bytes are ignored.
    if (std::uint8_t* at = uniform_at(location, 4)) {
        write_uniform(at, &v, 4);
    }
}

// Writes two floats into the reflected default block.
void OPENRAC_GLAPI uniform_2f(GLint location, GLfloat a, GLfloat b) {
    const float v[] = {a, b};

    // Writes to a location with no bytes are ignored.
    if (std::uint8_t* at = uniform_at(location, 8)) {
        write_uniform(at, v, 8);
    }
}

// Writes three floats into the reflected default block.
void OPENRAC_GLAPI uniform_3f(GLint location, GLfloat a, GLfloat b, GLfloat c) {
    const float v[] = {a, b, c};

    // Writes to a location with no bytes are ignored.
    if (std::uint8_t* at = uniform_at(location, 12)) {
        write_uniform(at, v, 12);
    }
}

// Writes four floats into the reflected default block.
void OPENRAC_GLAPI uniform_4f(GLint location, GLfloat a, GLfloat b, GLfloat c, GLfloat d) {
    const float v[] = {a, b, c, d};

    // Writes to a location with no bytes are ignored.
    if (std::uint8_t* at = uniform_at(location, 16)) {
        write_uniform(at, v, 16);
    }
}

// Writes vector array elements using the reflected stride.
void OPENRAC_GLAPI uniform_4fv(GLint location, GLsizei count, const GLfloat* v) {
    // An empty or invalid array write does nothing.
    if (location < 0 || count <= 0 || !v) {
        return;
    }

    // Each array element has its own location, at the reflected stride.
    for (GLsizei i = 0; i < count; ++i) {
        // Elements past the array's end are dropped.
        if (std::uint8_t* at = uniform_at(location + i, 16)) {
            write_uniform(at, v + static_cast<std::size_t>(i) * 4, 16);
        }
    }
}

namespace {

// Keeps matrix transposition outside the array loop without changing its float bit patterns.
void write_matrix(std::uint8_t* destination, const GLfloat* matrix, GLboolean transpose) {
    // Ordinary GL matrices already have the reflected block's column-major order.
    if (transpose == GL_FALSE) {
        write_uniform(destination, matrix, 64);
        return;
    }

    std::array<GLfloat, 16> transposed;

    // Swap rows and columns.
    for (std::size_t row = 0; row < 4; ++row) {
        // Copy one row into one column.
        for (std::size_t column = 0; column < 4; ++column) {
            transposed[column * 4 + row] = matrix[row * 4 + column];
        }
    }

    write_uniform(destination, transposed.data(), 64);
}

}  // namespace

// Writes matrix array elements, transposing when requested by GL.
void OPENRAC_GLAPI
uniform_matrix_4fv(GLint location, GLsizei count, GLboolean transpose, const GLfloat* v) {
    // An empty or invalid array write does nothing.
    if (location < 0 || count <= 0 || !v) {
        return;
    }

    // Each matrix of the array has its own location.
    for (GLsizei i = 0; i < count; ++i) {
        std::uint8_t* at = uniform_at(location + i, 64);

        // Matrices past the array's end are dropped.
        if (at == nullptr) {
            continue;
        }

        write_matrix(at, v + static_cast<std::size_t>(i) * 16, transpose);
    }
}

// Finds a named reflected block or returns the GL invalid index.
GLuint OPENRAC_GLAPI get_uniform_block_index(GLuint program, const GLchar* name) {
    Program* p = g->programs.find(program);

    // Only a linked program has blocks.
    if (p == nullptr || !p->linked || name == nullptr) {
        return wgl::GL_INVALID_INDEX;
    }

    // A block's index is its place in the reflected list.
    for (std::size_t i = 0; i < p->compiled.blocks.size(); ++i) {
        // Names are matched exactly.
        if (p->compiled.blocks[i].name == name) {
            return static_cast<GLuint>(i);
        }
    }

    return wgl::GL_INVALID_INDEX;
}

// Assigns the GL buffer binding consumed by a reflected block.
void OPENRAC_GLAPI uniform_block_binding(GLuint program, GLuint block, GLuint binding) {
    Program* p = g->programs.find(program);

    // A block index the program does not have is ignored.
    if (p != nullptr && block < p->block_bindings.size()) {
        p->block_bindings[block] = binding;
    }
}

#undef OPENRAC_GLAPI

// Retires a program's driver objects after all referencing frames finish.
void release_program(Program& p) {
    // No pre-warm job may use its modules or layout once they are handed to defer. What the
    // workers made for a kept program stays with it.
    prewarm_forget(p.serial, keeps_programs());

    // Only immutable objects are retained; a later link still starts with zero GL uniforms.
    if (retain_test_program(p)) {
        return;
    }

    destroy_program(p);
}

void destroy_program(Program& p) {
    // Relinking and deletion retire every pipeline referenced by the program's fast lookup.
    p.last_pipeline = VK_NULL_HANDLE;
    p.last_pipeline_key.clear();
    defer([vertex = p.vertex,
           fragment = p.fragment,
           clamped = p.fragment_clamped,
           compute = p.compute,
           pipeline = p.compute_pipeline,
           set_layout = p.set_layout,
           layout = p.layout] {
        vkDestroyShaderModule(g->device, vertex, nullptr);
        vkDestroyShaderModule(g->device, fragment, nullptr);
        vkDestroyShaderModule(g->device, clamped, nullptr);
        vkDestroyShaderModule(g->device, compute, nullptr);
        vkDestroyPipeline(g->device, pipeline, nullptr);
        vkDestroyPipelineLayout(g->device, layout, nullptr);
        vkDestroyDescriptorSetLayout(g->device, set_layout, nullptr);
    });
    // Its pipelines go with it.
    // Called by erase_program, on this thread, for each pipeline of the program: destroyed once
    // the frames that may still draw with it are done.
    g->pipelines.erase_program(p.serial, [](VkPipeline pipeline) {
        g->libraries.linked.erase(pipeline);
        defer([pipeline] { vkDestroyPipeline(g->device, pipeline, nullptr); });
    });
    // And the parts its pipelines were linked from (vk-pipeline-library).
    release_program_libraries(p.serial);
    p.vertex = p.fragment = VK_NULL_HANDLE;
    p.fragment_clamped = VK_NULL_HANDLE;
    p.clamped_tried = false;
    p.compute = VK_NULL_HANDLE;
    p.compute_pipeline = VK_NULL_HANDLE;
    p.set_layout = VK_NULL_HANDLE;
    p.layout = VK_NULL_HANDLE;
}

}  // namespace openrac::vkgl::detail
