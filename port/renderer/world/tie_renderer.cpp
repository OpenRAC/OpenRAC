// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-engine/src/tie_render.rs:
// ISC License, Copyright (c) 2026 ReRAC contributors.

#include "renderer/world/tie_renderer.h"

#include <algorithm>
#include <cstddef>

#include "renderer/world/gl_world.h"
#include "world_shaders.h"

namespace openrac::renderer::world {

using namespace openrac::renderer::world::gl;

namespace {

struct GpuVertex {
    float position[3];
    float delta[3];
    float uv[2];
    std::uint32_t info;
    std::uint32_t morph;
};

constexpr std::array<GsPass, 3> kListPass{
    GsPass::Opaque,
    GsPass::OpaqueTested,
    GsPass::ColorOnlyLowAlpha,
};

std::uint8_t draw_bits(const std::vector<GsDraw>& draws) {
    std::uint8_t bits = 0;

    // Set one bit per instance list a part's GS draws need, in kListPass order.
    for (const GsDraw& d : draws) {
        // Find the draw's pass among the three list passes.
        for (std::size_t i = 0; i < kListPass.size(); ++i) {
            // A pass outside the list passes sets no bit.
            if (d.pass == kListPass[i]) {
                bits = static_cast<std::uint8_t>(bits | (1u << i));
            }
        }
    }

    return bits;
}

std::uint32_t pack_normal_xy(const std::array<std::int16_t, 3>& n) {
    return static_cast<std::uint16_t>(n[0])
           | (std::uint32_t{static_cast<std::uint16_t>(n[1])} << 16);
}

// Returns a part's vertices as its mesh holds them.
std::vector<GpuVertex> pack_vertices(std::span<const TieVertex> part) {
    std::vector<GpuVertex> vertices;

    vertices.reserve(part.size());

    // Pack each vertex: slot and 12-bit TEX1 K in info; morph slots, fat and LOD in morph.
    for (const TieVertex& v : part) {
        const auto k12 = std::uint32_t{static_cast<std::uint16_t>(v.lod_k)} & 0xfffu;

        vertices.push_back({
            {v.position[0], v.position[1], v.position[2]},
            {v.delta[0], v.delta[1], v.delta[2]},
            {v.s, v.t},
            (v.slot & 63u) | (k12 << 20),
            (v.morph_slot1 & 63u) | ((v.morph_slot2 & 63u) << 6) | (std::uint32_t{v.fat} << 12)
                | ((v.lod & 3u) << 13),
        });
    }

    return vertices;
}

// Appends an instance's record: matrix, sphere, draw distance, colours and normals.
void pack_record(Words& records, const TieInstance& inst) {
    records.mat(inst.matrix)
        .f({inst.sphere[0], inst.sphere[1], inst.sphere[2], inst.draw_distance})
        .f({inst.sphere[3], 0.0f, 0.0f, 0.0f});

    // The instance's colour slots, one word each.
    for (const std::uint32_t c : inst.colours) {
        records.u(c);
    }

    // Each normal packs x and y in one word and z in the next.
    for (const auto& n : inst.normals) {
        records.u({pack_normal_xy(n), static_cast<std::uint16_t>(n[2])});
    }
}

}  // namespace

bool TieRenderer::init(RenderState& state, std::string& error) {
    (void)state;

    // The shared world context comes first; without it there is nothing to draw with.
    if (!context().init(error)) {
        return false;
    }

    return build_world_shader(
        m_shader,
        {"tie",
         shaders::tie_vert,
         shaders::tie_frag,
         {shaders::world_common_glsl, shaders::world_lights_glsl, shaders::display_blend_glsl}},
        error
    );
}

bool TieRenderer::load(const TieDrawData& data, std::string& error) {
    unload();
    m_constants = data.constants;
    m_instances = data.instances;
    m_textures = data.textures;
    load_classes(data.classes);
    load_instances();
    (void)error;

    return true;
}

void TieRenderer::load_classes(std::span<const TieClass> classes) {
    static constexpr std::array<Mesh::Attribute, 5> kAttributes{{
        {0, 3, GL_FLOAT, false, offsetof(GpuVertex, position)},
        {1, 3, GL_FLOAT, false, offsetof(GpuVertex, delta)},
        {2, 2, GL_FLOAT, false, offsetof(GpuVertex, uv)},
        {3, 1, GL_UNSIGNED_INT, true, offsetof(GpuVertex, info)},
        {4, 1, GL_UNSIGNED_INT, true, offsetof(GpuVertex, morph)},
    }};

    // One class per tie model, its parts uploaded as meshes.
    for (const TieClass& c : classes) {
        Class cls;

        cls.distances = c.lod_distances;

        // One mesh per part, with its texture and the colour slots it reads.
        for (const TiePart& p : c.parts) {
            const std::vector<GpuVertex> vertices = pack_vertices(p.vertices);
            Part part;

            part.mesh.create(bytes_of(vertices), sizeof(GpuVertex), kAttributes, p.indices);
            part.texture = p.texture;
            part.sampler = p.sampler;
            part.slots = p.slots_used;
            cls.parts.push_back(std::move(part));
        }

        m_classes.push_back(std::move(cls));
    }
}

void TieRenderer::load_instances() {
    Words records;

    m_part_draws.assign(m_instances.size(), {});

    // Each instance's record, and the draws its class's parts need.
    for (std::size_t ii = 0; ii < m_instances.size(); ++ii) {
        pack_record(records, m_instances[ii]);

        // An instance naming a missing class has a record but no draws.
        if (m_instances[ii].tie_class < m_classes.size()) {
            note_part_draws(ii);
        }
    }

    m_instance_records.upload(records.data(), RecordBuffer::Format::Rgba32ui, false);
    m_records.assign(m_instances.size() * 4, 0);
}

void TieRenderer::note_part_draws(std::size_t index) {
    const TieInstance& inst = m_instances[index];
    // Af of every slot a part reads (a fat vertex's colours blend two more).
    const Class& cls = m_classes[inst.tie_class];

    // Each part's GS draws for this instance, from its texture's and slots' alpha.
    for (const Part& part : cls.parts) {
        std::vector<std::uint8_t> alphas;

        // Collect the alpha of each of the 64 colour slots the part reads.
        for (std::size_t s = 0; s < 64; ++s) {
            // Bit s of the part's slot mask marks slot s as read.
            if ((part.slots >> s) & 1u) {
                alphas.push_back(static_cast<std::uint8_t>(inst.colours[s] >> 24));
            }
        }

        const AlphaRange texel = part.texture < m_textures.size() ? m_textures[part.texture].alpha
                                                                  : AlphaRange::opaque();
        m_part_draws[index].push_back(draw_bits(draws(kArefWorld, texel, AlphaRange::of(alphas))));
    }
}

void TieRenderer::unload() {
    // Free every part's GPU mesh before the classes go.
    for (Class& c : m_classes) {
        // The meshes are held by the parts.
        for (Part& p : c.parts) {
            p.mesh.release();
        }
    }

    m_classes.clear();
    m_instances.clear();
    m_textures.clear();
    m_part_draws.clear();
    m_records.clear();
}

void TieRenderer::render(const FrameInput& input, RenderState& state) {
    // No level is loaded, or it has no ties.
    if (m_classes.empty() || m_instances.empty()) {
        return;
    }

    WorldContext& ctx = context();

    ctx.prepare(input, state.target);
    clear_lists();
    m_frame.upload(cull_instances(ctx.frame(), ctx.camera()), RecordBuffer::Format::Rgba32ui, true);

    m_shader.use();
    m_instance_records.bind(1);
    m_frame.bind(2);
    // The GS does not cull, and instance matrices can mirror.
    glDisable(GL_CULL_FACE);
    draw_lists(ctx, state);
    reset_state();
}

void TieRenderer::clear_lists() {
    // Empty last frame's instance lists before they are refilled.
    for (Class& c : m_classes) {
        // The lists are held by the parts.
        for (Part& p : c.parts) {
            // One list per GS pass.
            for (auto& list : p.lists) {
                list.clear();
            }
        }
    }
}

std::vector<std::uint32_t> TieRenderer::cull_instances(
    const WorldFrame& frame, const WorldCamera& cam
) {
    std::vector<std::uint32_t> words(m_instances.size() * 8, 0);

    // Run TieProc's cull and LOD for each instance and file the visible ones into part lists.
    for (std::size_t ii = 0; ii < m_instances.size(); ++ii) {
        const TieInstance& inst = m_instances[ii];
        std::array<std::uint32_t, 4> rec{kTieCulled, 0, 0, 0};

        // An instance with no class, or one the occlusion mask hides, stays culled.
        if (inst.tie_class < m_classes.size() && inst.occlusion.visible(frame.occlusion)) {
            // Instance +0x04 is an s32, converted at load; TieProc caps it.
            const float distance = std::min(inst.draw_distance, m_constants.tie_draw_cap);
            const Vec3 c = cam.to_camera({inst.sphere[0], inst.sphere[1], inst.sphere[2]});

            rec = tie_record(
                c,
                inst.sphere[3],
                distance,
                m_classes[inst.tie_class].distances,
                frame.fog,
                cam.tan_x,
                cam.tan_y
            );
        }

        std::copy(rec.begin(), rec.end(), m_records.begin() + static_cast<std::ptrdiff_t>(ii * 4));
        std::copy(rec.begin(), rec.end(), words.begin() + static_cast<std::ptrdiff_t>(ii * 8));
        words[ii * 8 + 4] = ii < frame.tie_lights.size() ? frame.tie_lights[ii] : kNoLights;

        // A culled instance draws nothing.
        if ((rec[0] & 0xffu) == kTieCulled) {
            continue;
        }

        file_instance(m_classes[inst.tie_class], ii);
    }

    return words;
}

void TieRenderer::file_instance(Class& cls, std::size_t index) {
    // File the instance into each list its part's draws need.
    for (std::size_t pi = 0; pi < cls.parts.size(); ++pi) {
        const std::uint8_t bits = m_part_draws[index][pi];

        // One list per GS pass.
        for (std::size_t l = 0; l < 3; ++l) {
            // Bit l marks the part as needing kListPass[l].
            if ((bits >> l) & 1u) {
                cls.parts[pi].lists[l].push_back(static_cast<std::uint32_t>(index));
            }
        }
    }
}

void TieRenderer::draw_lists(WorldContext& ctx, RenderState& state) {
    const int max_level_uniform = m_shader.uniform("u_max_level");

    // Draw each part once per non-empty list, instanced over that list.
    for (Class& cls : m_classes) {
        // Each part binds its own texture before its draws.
        for (Part& p : cls.parts) {
            // A part no visible instance uses this frame is skipped.
            if (p.lists[0].empty() && p.lists[1].empty() && p.lists[2].empty()) {
                continue;
            }

            draw_part(ctx, state, p, max_level_uniform);
        }
    }
}

void TieRenderer::draw_part(WorldContext& ctx, RenderState& state, Part& p, int max_level_uniform) {
    const WorldTexture empty;
    const WorldTexture& t = p.texture < m_textures.size() ? m_textures[p.texture] : empty;

    ctx.bind_texture(state.textures, t, p.sampler, 0);
    glUniform1f(max_level_uniform, static_cast<float>(t.mip_levels.size()));

    // One instanced draw per GS pass that has instances.
    for (std::size_t l = 0; l < 3; ++l) {
        // No instance needs this pass.
        if (p.lists[l].empty()) {
            continue;
        }

        p.mesh.set_instance_ids(5, p.lists[l]);
        p.mesh.bind();
        set_gs_draw(m_shader, {kListPass[l], kArefWorld});
        p.mesh.draw_instanced(static_cast<int>(p.lists[l].size()));
        count_draw(state, p.mesh.index_count() * p.lists[l].size());
    }
}

void TieRenderer::release() {
    unload();
    m_instance_records.release();
    m_frame.release();
    m_shader.release();
    context().release();
}

}  // namespace openrac::renderer::world
