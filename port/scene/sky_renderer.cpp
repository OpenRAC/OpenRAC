// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// LevelScene's sky phase, part of level_renderer.h: current shadows, atmosphere transport and
// preserved sky colour in one scope.
#include <algorithm>
#include <climits>
#include <stdexcept>

#include "common/stats.h"
#include "renderer/frame/colour_graph.h"
#include "renderer/frame/surface_chain.h"
#include "renderer/gl/gl.h"
#include "scene/level_lighting.h"
#include "scene/level_renderer.h"
#include "scene/level_renderer_internal.h"

namespace openrac::scene {
using namespace gl;
using namespace render_detail;

namespace {
// Returns the authored affine shell transform, or identity without a supplied override.
renderer::Mat4 sky_shell_matrix(const renderer::FrameInput& input, int shell) {
    renderer::Mat4 result = renderer::identity();

    // Negative and absent slots retain exported geometry without a live transform.
    if (shell < 0 || shell >= static_cast<int>(input.sky_shells.size())
        || (input.sky_shell_mask & (1u << shell)) == 0) {
        return result;
    }

    // The shell's matrix as the game drew it this tick; its translation is in the game's
    // sky units, the vertices were exported in 1/1024ths of them (extractor/sky.py).
    result = input.sky_shells[static_cast<std::size_t>(shell)];
    result[3] = result[7] = result[11] = 0.0f;
    result[12] /= 1024.0f;
    result[13] /= 1024.0f;
    result[14] /= 1024.0f;
    result[15] = 1.0f;

    return result;
}

// Whether sky shell `shell` is among `shells`, given the shells the game drew under the sky's
// sprites (`under_sprites`, a bit each). A shell with no number lies over them.
bool sky_shell_drawn(SkyShells shells, int shell, unsigned under_sprites) {
    const bool under = shell >= 0 && shell < static_cast<int>(sizeof(unsigned) * CHAR_BIT)
                       && (under_sprites & (1u << shell)) != 0;

    // Each half of the sky takes its own shells; the whole sky takes them all.
    switch (shells) {
        case SkyShells::UnderSprites:
            return under;
        case SkyShells::OverSprites:
            return !under;
        case SkyShells::All:
            return true;
    }

    return true;
}

// Sorts `buffers` by name and keeps each buffer once, for a pass's input list.
void sort_unique_buffers(std::vector<renderer::RasterBuffer>& buffers) {
    std::ranges::sort(buffers, {}, &renderer::RasterBuffer::name);
    const auto distinct_buffers = std::ranges::unique(buffers, {}, &renderer::RasterBuffer::name);

    buffers.erase(distinct_buffers.begin(), distinct_buffers.end());
}

// Sorts `textures` and keeps each texture once, for a pass's input list.
void sort_unique_textures(std::vector<unsigned>& textures) {
    std::ranges::sort(textures);
    const auto distinct_images = std::ranges::unique(textures);

    textures.erase(distinct_images.begin(), distinct_images.end());
}

}  // namespace

bool LevelScene::can_prepare_atmosphere(const renderer::FrameInput& input) const {
    return m_lighting && m_lighting->prepares_atmosphere_chain()
           && m_lighting->atmosphere_wanted(input) && !input.keep_colour
           && renderer::surface_chain_enabled() && renderer::colour_graph_enabled();
}

void LevelScene::prepare_atmosphere_inputs(
    const renderer::FrameInput& input, renderer::RenderState& state
) {
    // The first sky or terrain consumer prepares transport once for this displayed frame.
    if (!m_lighting || state.depth_prepass || state.atmosphere_prepared) {
        return;
    }

    // Atmosphere samples the same current-frame shadow maps as later early lighting.
    if (m_lighting->atmosphere_wanted(input) && !state.world_shadows_prepared) {
        prepare_shadows(input, state);
        state.world_shadows_prepared = true;
    }

    const auto fog = visible_fog();
    m_lighting->prepare_atmosphere(*this, input, state.target, fog.colour, fog.params);
    state.atmosphere_prepared = true;
}

void LevelScene::prepare_atmosphere(
    const renderer::FrameInput& input, renderer::RenderState& state
) {
    // Missing-sky levels still compose shadow and transport preparation before terrain colour.
    if (can_prepare_atmosphere(input) && !renderer::collecting_surface_chain()) {
        const auto result = renderer::run_surface_chain([this, &input, &state] {
            prepare_atmosphere_inputs(input, state);
        });

        // Terrain cannot sample a transport buffer whose shared plan was rejected.
        if (!result) {
            throw std::runtime_error(result.error().message);
        }

        return;
    }

    prepare_atmosphere_inputs(input, state);
}

// One frame's sky draws and what they read, kept alive until the colour pass that draws them runs.
//
// Shared between record_sky and the pass's callback; a batch still held by a pass is not reused.
struct LevelScene::SkyDrawBatch {
    // One primitive of a sky shell, drawn instanced over its group.
    struct ShellDraw {
        unsigned vao;                                           // The group's vertex array.
        GLsizei instances;                                      // The group's instance count.
        GLsizei indices;                                        // The primitive's index count.
        std::size_t first_index;                                // Its first index in the buffer.
        renderer::TexturePool::PreparedTextureColours colours;  // Its prepared texture.
        std::array<float, 3> tint;                              // The lighting hook's sky tint.
        renderer::Mat4 shell;                                   // The shell's own transform.
    };

    // The draws in the order the level lists them, which is the order they blend in.
    std::vector<ShellDraw> draws;
    // The buffers and textures the draws read, sorted and unique, for the pass's input list.
    std::vector<renderer::RasterBuffer> geometry;
    std::vector<unsigned> textures;
    // The target drawn into.
    renderer::RenderTarget target;
    // The camera's projection times its view with the translation taken out.
    renderer::Mat4 view_projection;
};

void LevelScene::draw_sky(
    const renderer::FrameInput& input, renderer::RenderState& state, SkyShells shells
) {
    sync_position_stream();

    // The lighting's deformation is updated before any layer draws.
    if (m_lighting) {
        m_lighting->prepare_deformation(input, *this);
    }

    render_sky(input, state, shells);
}

void LevelScene::record_sky(
    const renderer::FrameInput& input, renderer::RenderState& state, SkyShells shells
) {
    const auto batch = free_sky_batch();

    collect_sky_draws(input, state, shells, *batch);
    sort_unique_buffers(batch->geometry);
    sort_unique_textures(batch->textures);
    prepare_atmosphere_inputs(input, state);

    // A level with no authored sky still gets the fog overlay below.
    if (!batch->draws.empty()) {
        // The shells follow camera rotation. Blend them in their original order.
        renderer::Mat4 rotation = input.camera.view;

        rotation[12] = rotation[13] = rotation[14] = 0.0f;
        batch->view_projection = renderer::multiply(input.camera.projection, rotation);
        batch->target = state.target;
        const auto result = renderer::colour_pass(
            "authored sky",
            batch->target,
            [this, &state, batch] { draw_sky_batch(*batch, state); },
            renderer::ColourAttachments::Colour,
            {.textures = batch->textures, .geometry = batch->geometry}
        );

        // A colour pass that could not be recorded is a hard error.
        if (!result) {
            throw std::runtime_error(result.error().message);
        }
    }

    // The fog overlay composites over the authored sky, once it is all drawn.
    if (m_lighting && shells != SkyShells::UnderSprites) {
        m_lighting->draw_atmosphere_sky(state.target);
    }
}

std::shared_ptr<LevelScene::SkyDrawBatch> LevelScene::free_sky_batch() {
    // A pending graph callback keeps its batch leased, including when another view records sky
    // before the first view has drained. Free batches retain their vector capacity.
    const auto free = std::ranges::find_if(m_sky_draw_batches, [](const auto& batch) {
        return batch.use_count() == 1;
    });
    const auto batch = free != m_sky_draw_batches.end()
                           ? *free
                           : m_sky_draw_batches.emplace_back(std::make_shared<SkyDrawBatch>());

    batch->draws.clear();
    batch->geometry.clear();
    batch->textures.clear();

    return batch;
}

void LevelScene::collect_sky_draws(
    const renderer::FrameInput& input,
    renderer::RenderState& state,
    SkyShells shells,
    SkyDrawBatch& batch
) {
    auto& geometry = batch.geometry;

    // Resolve any texture uploads or upscale cache misses before collecting atmosphere work.
    for (const Group& group : m_groups[static_cast<std::size_t>(Layer::Sky)]) {
        const auto& primitives = m_models[group.model].primitives;

        // An empty sky group or a model with no primitives adds nothing to draw.
        if (group.count == 0 || primitives.empty()) {
            continue;
        }

        const auto buffers = buffers_of(group.model);

        geometry.push_back({buffers.vertices, buffers.vertex_count * sizeof(Vertex)});
        geometry.push_back({buffers.indices, buffers.index_count * sizeof(std::uint32_t)});

        // The separate position stream is read too when the scene uploads one.
        if (m_position_stream && buffers.positions) {
            geometry.push_back({buffers.positions, buffers.vertex_count * 3 * sizeof(float)});
        }

        geometry.push_back(
            {group.instances, static_cast<std::size_t>(group.count) * sizeof(InstanceData), true}
        );
        add_sky_primitive_draws(group, input, state, shells, batch);
    }
}

void LevelScene::add_sky_primitive_draws(
    const Group& group,
    const renderer::FrameInput& input,
    renderer::RenderState& state,
    SkyShells shells,
    SkyDrawBatch& batch
) {
    // One draw per primitive, with its texture, its tint and its shell's matrix.
    for (const Primitive& primitive : m_models[group.model].primitives) {
        // A shell of the other half of the sky is drawn by that half's pass.
        if (!sky_shell_drawn(shells, primitive.shell, input.sky_shells_under_sprites)) {
            continue;
        }

        const Material& material = m_materials[static_cast<std::size_t>(primitive.material)];

        const renderer::TextureHandle texture =
            material.image >= 0 ? m_textures[static_cast<std::size_t>(material.image)] : m_white;
        const auto colours = state.textures.prepare_texture_colours(
            texture, input.texture_filter, !material.clamp_s, !material.clamp_t
        );
        batch.textures.push_back(colours.source);

        // An upscaled copy is read by the same draw, so it is listed too.
        if (colours.upscaled) {
            batch.textures.push_back(colours.upscaled);
        }

        const auto tint = m_lighting ? m_lighting->sky_tint(group.model, primitive.material)
                                     : std::array<float, 3>{1, 1, 1};
        batch.draws.push_back(
            {group.vao,
             group.count,
             static_cast<GLsizei>(primitive.index_count),
             primitive.first_index,
             colours,
             tint,
             sky_shell_matrix(input, primitive.shell)}
        );
    }
}

void LevelScene::draw_sky_batch(const SkyDrawBatch& batch, renderer::RenderState& state) {
    const stats::Scope timing("sky colour", stats::kGpu);
    const auto& target = batch.target;

    glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
    glViewport(0, 0, target.width, target.height);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_CULL_FACE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
    m_sky.use();
    glUniformMatrix4fv(m_sky.uniform("view_projection"), 1, GL_FALSE, batch.view_projection.data());
    const int tint_uniform = m_sky.uniform("sky_tint");
    const int shell_uniform = m_sky.uniform("shell");

    // Draw the shells in the order the level lists them, so they blend in that order.
    for (const auto& draw : batch.draws) {
        glBindVertexArray(draw.vao);
        state.textures.bind_texture_colours(draw.colours, m_sky);
        glUniform3f(tint_uniform, draw.tint[0], draw.tint[1], draw.tint[2]);
        glUniformMatrix4fv(shell_uniform, 1, GL_FALSE, draw.shell.data());
        glDrawElementsInstanced(
            GL_TRIANGLES,
            draw.indices,
            GL_UNSIGNED_INT,
            offset(draw.first_index * sizeof(std::uint32_t)),
            draw.instances
        );
        ++state.stats.draw_calls;
        state.stats.triangles += draw.indices / 3;
    }

    glDisable(GL_BLEND);
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
    glBindVertexArray(0);
}

void LevelScene::render_sky(
    const renderer::FrameInput& input, renderer::RenderState& state, SkyShells shells
) {
    // Outside a surface chain, or inside one already, the sky records straight away.
    if (!can_prepare_atmosphere(input) || renderer::collecting_surface_chain()) {
        record_sky(input, state, shells);
        return;
    }

    const auto result = renderer::run_surface_chain([this, &input, &state, shells] {
        record_sky(input, state, shells);
    });

    // A surface chain that could not run is a hard error.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }
}

}  // namespace openrac::scene
