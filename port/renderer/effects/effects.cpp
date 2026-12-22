// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The effect renderer's code (effects.h): the effect quads, the strips and the liquids, drawn
// through the direct renderer's GS state. Also here: the off-screen targets the 2D path drew,
// sampled where an effect's TEX0 names them, and the haze patches that move the picture behind
// them.

#include "renderer/effects/effects.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

#include "common/log.h"
#include "common/stats.h"
#include "renderer/direct/direct.h"
#include "renderer/direct/gs.h"
#include "renderer/effects/shader_sources.h"
#include "renderer/effects/strip_clip.h"
#include "renderer/frame/colour_graph.h"
#include "renderer/frame/raster_pass.h"
#include "renderer/frame/surface_chain.h"
#include "renderer/gl/gl.h"
#include "renderer/settings/render_opt.h"
#include "renderer/textures/texture_pack.h"
#include "renderer_shaders.h"

namespace openrac::renderer {

// The GL texture of the off-screen target the 2D path drew at TEX0's block (g_offscreen_textures),
// or 0.
unsigned EffectRenderer::offscreen_texture(std::uint64_t tex0_bits, std::uint32_t tbp) {
    // Without sampled targets the 2D path keeps no off-screen textures to look up.
    if (!g_quads_sample_targets) {
        return 0;
    }

    const std::uint32_t block = tbp != 0 ? tbp : gs::Tex0::decode(tex0_bits).tbp0;

    // The texture block is the target's key: the one whose block matches is the one drawn there.
    for (const OffscreenTexture& o : g_offscreen_textures) {
        // This target was drawn at the block the quad samples.
        if (o.block == block) {
            return o.texture;
        }
    }

    return 0;
}

using namespace gl;

std::array<float, 2> offscreen_target_st(std::uint64_t tex0_bits, float s, float t) {
    const gs::Tex0 tex0 = gs::Tex0::decode(tex0_bits);
    const float pixels = static_cast<float>(kOffscreenPixels);

    return {
        s * static_cast<float>(tex0.width()) / pixels,
        1.0f - t * static_cast<float>(tex0.height()) / pixels
    };
}

std::array<float, 2> frame_copy_st(float s, float t, float picture_scale_x) {
    const float k = picture_scale_x > 0.0f ? picture_scale_x : 1.0f;

    return {0.5f + (s - 0.5f) * k, 1.0f - t};
}

bool any_frame_copy(std::span<const EffectStrip> strips) {
    return std::ranges::any_of(strips, [](const EffectStrip& s) {
        return s.frame_copy && s.count >= 3;
    });
}

namespace {

// How far a haze patch at full strength moves the picture behind it, a part of its radius on the
// screen (Haze: the offset in pixels is the strength times the radius in pixels). The game moves
// its corners by a few hundredths of the picture; this keeps the shimmer subtle at any size.
constexpr float kFrameCopyHazeStrength = 0.12f;

// A strip that only writes the destination alpha: the colour is (A - B) C + Cd with A = B.
bool alpha_only_strip(const EffectStrip& strip) {
    const gs::Alpha a = gs::Alpha::decode(strip.alpha);

    return !strip.blend_disabled && !strip.frame_copy && a.a == a.b && a.d == 1;
}

// Whether `s` has a triangle's corners and all of them lie in `vertices`.
bool strip_in_range(const EffectStrip& s, std::span<const EffectVertex> vertices) {
    return s.count >= 3 && s.first <= vertices.size() && s.count <= vertices.size() - s.first;
}

// Whether `copy` and `mask` (as many corners each) lie over the same corners, to a thousandth of a
// unit.
bool same_corners(
    std::span<const EffectVertex> vertices, const EffectStrip& copy, const EffectStrip& mask
) {
    bool same = true;

    // Compare the two strips corner by corner, to a thousandth of a unit.
    for (std::uint32_t k = 0; k < copy.count; ++k) {
        const EffectVertex& a = vertices[copy.first + k];
        const EffectVertex& b = vertices[mask.first + k];

        same = same && std::abs(a.x - b.x) < 1e-3f && std::abs(a.y - b.y) < 1e-3f
               && std::abs(a.z - b.z) < 1e-3f;
    }

    return same;
}

// The mask of the copy strips[i]: the last strip before it that writes only alpha over the same
// corners (the game's first frame copy of a frame may come between), or none.
std::optional<std::size_t> haze_mask(
    std::span<const EffectStrip> strips,
    std::span<const EffectVertex> vertices,
    const std::vector<bool>& drop,
    std::size_t i
) {
    const EffectStrip& copy = strips[i];

    // Look back at most four strips for the copy's mask, skipping strips already paired.
    for (std::size_t back = 1; back <= 4 && back <= i; ++back) {
        const std::size_t j = i - back;
        const EffectStrip& mask = strips[j];

        // Only an alpha-only strip in range with as many corners as the copy can be its mask.
        if (drop[j] || !alpha_only_strip(mask) || !strip_in_range(mask, vertices)
            || mask.count != copy.count) {
            continue;
        }

        // Every corner matched: this strip is the copy's mask.
        if (same_corners(vertices, copy, mask)) {
            return j;
        }
    }

    return std::nullopt;
}

// The haze patch of a frame copy over `corners` through a mask over `masked`: its centre, the
// radius of the circle inside its square and its strength. None for a patch of no size or none.
std::optional<std::array<float, 5>> haze_patch(
    std::span<const EffectVertex> corners, std::span<const EffectVertex> masked
) {
    float cx = 0.0f;
    float cy = 0.0f;
    float cz = 0.0f;

    // Sum the corners to find the patch's centre.
    for (const EffectVertex& v : corners) {
        cx += v.x;
        cy += v.y;
        cz += v.z;
    }

    const float n = static_cast<float>(corners.size());

    cx /= n;
    cy /= n;
    cz /= n;
    // The square's corners are its half diagonal from the centre: half its side is that over
    // the square root of two, the circle inside the square.
    float reach = 0.0f;

    // The farthest corner from the centre gives the patch's reach.
    for (const EffectVertex& v : corners) {
        reach = std::max(reach, std::hypot(v.x - cx, v.y - cy, v.z - cz));
    }

    // The mask's alpha (0x80 opaque): how much of the copy the patch lets through.
    float fade = 0.0f;

    // The strongest mask alpha is how much of the copy shows.
    for (const EffectVertex& v : masked) {
        fade = std::max(fade, static_cast<float>(v.rgba >> 24) / 128.0f);
    }

    fade = std::clamp(fade, 0.0f, 1.0f);

    // A patch with no size or no strength leaves no haze in its place.
    if (!(reach > 0.0f && fade > 0.0f)) {
        return std::nullopt;
    }

    return std::array<float, 5>{cx, cy, cz, reach / std::sqrt(2.0f), kFrameCopyHazeStrength * fade};
}

// Removes the strips marked in `drop`, keeping the rest in their order.
void drop_strips(std::vector<EffectStrip>& strips, const std::vector<bool>& drop) {
    std::size_t kept = 0;

    // Keep the strips not turned into haze, in their order.
    for (std::size_t i = 0; i < strips.size(); ++i) {
        // A patch's copy and mask were both turned into haze; the rest stay.
        if (!drop[i]) {
            strips[kept++] = strips[i];
        }
    }

    strips.resize(kept);
}

}  // namespace

void frame_copy_haze(
    std::vector<EffectStrip>& strips,
    std::span<const EffectVertex> vertices,
    std::vector<std::array<float, 5>>& haze
) {
    std::vector<bool> drop(strips.size(), false);

    // Each frame copy after the first strip may be a haze patch over its mask.
    for (std::size_t i = 1; i < strips.size(); ++i) {
        const EffectStrip& copy = strips[i];

        // A strip that is no frame copy, or reads past the vertices, is not a patch.
        if (!copy.frame_copy || !strip_in_range(copy, vertices)) {
            continue;
        }

        const auto m = haze_mask(strips, vertices, drop, i);

        // A copy with no mask over the same corners stays a strip.
        if (!m) {
            continue;
        }

        const EffectStrip& mask = strips[*m];

        const auto patch = haze_patch(
            vertices.subspan(copy.first, copy.count), vertices.subspan(mask.first, mask.count)
        );

        drop[*m] = drop[i] = true;

        // A patch with no size or no strength is dropped with no haze left in its place.
        if (patch) {
            haze.push_back(*patch);
        }
    }

    drop_strips(strips, drop);
}

bool test_writes_z(std::uint64_t test) {
    // A TEST whose alpha test never passes and keeps only the colour writes no Z: a layer over
    // the picture, not a surface (Oltanis's ice, the first of its passes, drawn from callback
    // list 1 after the mobys).
    const gs::Test t = gs::Test::decode(test);

    return !(
        t.ate && t.atst == gs::AlphaTest::Never
        && (t.afail == gs::AlphaFail::FbOnly || t.afail == gs::AlphaFail::RgbOnly)
    );
}

bool liquid_strip(std::uint64_t alpha, std::uint64_t test) {
    return (alpha & 0xFF) == 0x64 && ((alpha >> 32) & 0xFF) > 0x60 && test_writes_z(test);
}

bool before_mobys_writes_z(const EffectStrip& strip) {
    // A strip with its Z masked, or a test that keeps no Z, writes no depth.
    if (strip.z_masked || !test_writes_z(strip.test)) {
        return false;
    }

    // A liquid, or a strip whose ZBUF writes Z, writes its depth.
    if (liquid_strip(strip.alpha, strip.test) || strip.z_written) {
        return true;
    }

    // An alpha test that keeps some pixels: a surface drawn where its texture is (Dobbo's water,
    // GEQUAL 0x10). A layer with no test and no ZBUF of its own is a glow over the surface under
    // it, which writes the depth the surface has already.
    const gs::Test t = gs::Test::decode(strip.test);

    return t.ate && t.atst != gs::AlphaTest::Never && t.atst != gs::AlphaTest::Always;
}

bool liquid_pass_strip(const EffectStrip& strip) {
    // A native strip's place was decided when it was sent: before the mobys or after them.
    if (strip.native) {
        return strip.before_mobys;
    }

    // A strip sent before the world's mobys is drawn where the game drew it, with the liquids:
    // Dobbo's water (ALPHA 0x44, TEST 0x5310B, from the draw callback list after the ties) is one;
    // drawn after the mobys it would cover the Dynamo's platforms over it.
    return strip.before_mobys || liquid_strip(strip.alpha, strip.test);
}

namespace {

// A draw can establish early depth only if every covered sample writes both colour and depth.
bool opaque_effect(std::uint64_t alpha, std::uint64_t test, bool full_vertex_alpha) {
    const auto t = gs::Test::decode(test);

    // Only a GEQUAL depth test with no destination alpha test, and an alpha test every opaque pixel
    // passes, may write the depth early.
    if (!t.zte || t.ztst != gs::DepthTest::Gequal || t.date
        || (t.ate && t.atst != gs::AlphaTest::Always
            && !(full_vertex_alpha && t.atst == gs::AlphaTest::Gequal && t.aref <= 0x80))) {
        return false;
    }

    const auto b = gs::Alpha::decode(alpha);

    return (b.a == b.b && b.d == 0)
           || (b.a == 0 && b.b == 1 && b.d == 1
               && ((b.c == 2 && b.fix == 0x80) || (b.c == 0 && full_vertex_alpha)));
}

// A draw can move earlier only when frame transfers leave its sampled pages unchanged.
bool uses_frame_uploads(const gs::Tex0& texture, const FrameInput& input) {
    // Content keys refer to RGBA textures placed before rendering, outside GS memory.
    if (texture.tbp0 > 0x3FFF) {
        return false;
    }

    return std::ranges::any_of(input.effect_uploads, [&](const ImageUpload& upload) {
        const auto end = upload.end_block();
        const auto covers = [&](std::uint32_t block) {
            return upload.dbp <= block && block < end;
        };
        return covers(texture.tbp0) || (palette_entries(texture.psm) != 0 && covers(texture.cbp));
    });
}

// Whether two quads have one GS state but for their textures: everything but the texture is the
// same along a pair run, so every quad of it has one GS state. Of TEX0 a placed texture's draw
// reads only TCC and TFX (apply): the rest names the texture.
bool same_quad_state(const EffectQuad& a, const EffectQuad& b) {
    constexpr std::uint64_t kTccTfx = std::uint64_t{7} << 34;

    return (a.tex0 & kTccTfx) == (b.tex0 & kTccTfx) && a.tex1 == b.tex1 && a.clamp == b.clamp
           && a.alpha == b.alpha && a.cbp == b.cbp && a.registers == b.registers && a.test == b.test
           && a.zbuf == b.zbuf;
}

// The minifying filter of a texture with mipmaps (`chain`) or without, `linear` or nearest.
GLenum minify_filter(bool chain, bool linear) {
    // With mipmaps: two levels blended, or the nearest level's nearest texel.
    if (chain) {
        return linear ? GL_LINEAR_MIPMAP_LINEAR : GLenum{0x2700} /* NEAREST_MIPMAP_NEAREST */;
    }

    return linear ? GL_LINEAR : GL_NEAREST;
}

}  // namespace

bool opaque_effect_strip(const EffectStrip& strip, std::span<const EffectVertex> vertices) {
    // A native strip is drawn in its place with its own material: never moved to the opaque pass.
    if (strip.native) {
        return false;
    }

    // Strips with a surface, no Z write, too few or out of range vertices are not opaque surfaces.
    if (strip.surface != 0 || strip.z_masked || strip.count < 3 || strip.first > vertices.size()
        || strip.count > vertices.size() - strip.first
        || (!strip.z_written && !liquid_strip(strip.alpha, strip.test))) {
        return false;
    }

    const auto alpha = strip.blend_disabled ? 0 : strip.alpha;

    // The blend leaves the colour opaque whatever the vertex alpha is.
    if (opaque_effect(alpha, strip.test, false)) {
        return true;
    }

    const bool full_vertex_alpha = !gs::Tex0::decode(strip.tex0).tcc
                                   && std::ranges::all_of(
                                       vertices.subspan(strip.first, strip.count),
                                       [](const EffectVertex& v) { return (v.rgba >> 24) == 0x80; }
                                   );

    return full_vertex_alpha && opaque_effect(alpha, strip.test, true);
}

bool opaque_effect_quad(const EffectQuad& quad) {
    // A native quad is drawn in its place among the quads: it is not moved to the opaque pass.
    if (quad.native) {
        return false;
    }

    const bool full_vertex_alpha = !gs::Tex0::decode(quad.tex0).tcc
                                   && std::ranges::all_of(quad.rgba, [](std::uint32_t colour) {
                                          return (colour >> 24) == 0x80;
                                      });
    return quad.registers && !gs::Zbuf::decode(quad.zbuf).zmsk
           && opaque_effect(quad.alpha, quad.test, full_vertex_alpha);
}

bool EffectRenderer::draws(const EffectStrip& strip, const FrameInput& input) const {
    const bool uploads = strip.uploads >= 0 && strip.upload_count > 0;

    // An opaque strip that neither uploads nor samples this frame's uploads goes to the opaque
    // pass.
    if (input.opaque_effects && (m_split_opaque || m_part == EffectPart::Opaque)
        && opaque_effect_strip(strip, input.strip_vertices) && !uploads
        && !uses_frame_uploads(gs::Tex0::decode(strip.tex0), input)) {
        // Moving an upload changes earlier consumers too. Keep all transfers and their
        // dependent draws in the original sequence, including interior blocks and palettes.
        return m_part == EffectPart::Opaque;
    }

    const bool liquid = liquid_pass_strip(strip);

    // The other parts split the rest between the liquid pass and the rest pass.
    switch (m_part) {
        case EffectPart::Opaque:
            return false;
        case EffectPart::Liquids:
            return liquid;
        case EffectPart::Rest:
            return !liquid;
        case EffectPart::Sky:
            return false;
        case EffectPart::All:
            break;
    }

    return true;
}

bool EffectRenderer::draws(const EffectQuad& quad, const FrameInput& input) const {
    // The sky's sprites go to the sky's part, or to the part that draws every quad.
    if (quad.sky || m_part == EffectPart::Sky) {
        return quad.sky && (m_part == EffectPart::Sky || m_part == EffectPart::All);
    }

    // A native quad names no GS block: it is never an off-screen target's nor moved earlier.
    if (quad.native) {
        return m_part == EffectPart::All || m_part == EffectPart::Rest;
    }

    // An opaque quad with no off-screen target may go to the opaque pass.
    if (input.opaque_effects && (m_split_opaque || m_part == EffectPart::Opaque)
        && opaque_effect_quad(quad) && offscreen_texture(quad.tex0, quad.tbp) == 0) {
        // Content keys are placed before rendering. Raw GS addresses must stay with the original
        // upload sequence if this frame can replace their texture or palette.
        auto tex = gs::Tex0::decode(quad.tex0);
        const auto pixels = quad.tbp != 0 ? quad.tbp : tex.tbp0;

        // A quad with its own block samples there, and its palette at its own CLUT block.
        if (quad.tbp != 0) {
            tex.tbp0 = quad.tbp;
            tex.cbp = quad.cbp;
        }

        // A content key (past GS memory), or a quad that neither uploads nor samples this frame's
        // uploads, may move.
        if (pixels > 0x3FFF || (quad.uploads < 0 && !uses_frame_uploads(tex, input))) {
            return m_part == EffectPart::Opaque;
        }
    }

    return m_part == EffectPart::All || m_part == EffectPart::Rest;
}

bool EffectRenderer::init(RenderState& state, std::string& error) {
    (void)state;
    m_quad_shader.release();
    m_test_shader.release();
    m_untextured_shader.release();
    m_depth_shader.release();

    // Only the opaque part draws the depth-only pass, so only it builds that shader.
    if (m_part == EffectPart::Opaque
        && !m_depth_shader.build(
            "opaque effects depth", shaders::effect_vert, shaders::effect_depth_frag, error
        )) {
        return false;
    }

    m_test_plain = false;
    m_active_shader = nullptr;
    const std::string tested_fragment = effect_sources::base_fragment(false);

    const std::string original_fragment =
        effect_sources::base_fragment(render_opt::enabled(render_opt::Opt::EffectStaticControls));

    // Without the effect shader (the plain one at least) no effects can be drawn.
    if (!build_effect_shader(original_fragment, error)) {
        return false;
    }

    build_quad_shader(original_fragment, error);
    build_tested_shader(tested_fragment, error);
    build_untextured_shader(error);
    glGenVertexArrays(1, &m_vao);
    glGenBuffers(1, &m_vbo);
    bind_vertex_stream(m_vao, 0);

    // On Vulkan the quads are drawn from an index buffer, with four vertices a quad, not six.
    if (gl::is_vulkan()) {
        glGenVertexArrays(1, &m_quad_vao);
        glGenBuffers(1, &m_quad_indices);
    }

    glBindVertexArray(0);

    return true;
}

bool EffectRenderer::build_effect_shader(const std::string& original_fragment, std::string& error) {
    std::string fragment = original_fragment;
    std::string vertex_source(shaders::effect_vert);

    // A material that fails to start is dropped and the plain shaders are used.
    if (m_material) {
        // The material could not set itself up: log it and go on without it.
        if (!m_material->init(error)) {
            log::warn("Optional effect material unavailable: {}", error);
            m_material->release();
            m_material.reset();
            error.clear();
        } else {
            vertex_source = effect_sources::vertex(m_material->vertex_source());
            fragment = effect_sources::fragment(std::move(fragment), m_material->fragment_source());
        }
    }

    // The quads are drawn by m_shader, and may go in pair runs (pair_quads), without a material or
    // when the material is only its plain quad source (no quad shader of its own).
    m_pair_shader =
        !m_material || (m_material->quad_fragment_source().has_value() && !quad_shader_needed());

    // The pair shader reads a second texture for quads in pair runs; both stages get the define.
    if (m_pair_shader) {
        vertex_source =
            effect_sources::with_define(std::move(vertex_source), "OPENRAC_EFFECT_PAIR");
        fragment = effect_sources::with_define(std::move(fragment), "OPENRAC_EFFECT_PAIR");
    }

    m_effect_vertices_deformed =
        vertex_source.find("#define OPENRAC_EFFECT_POSITION") != std::string::npos;

    // A shader with the material's sources that fails to build falls back to the plain one.
    if (!m_shader.build("effect", vertex_source, fragment, error)) {
        // The plain shader failed: nothing to fall back to.
        if (!m_material) {
            return false;
        }

        log::warn("Optional effect shader unavailable: {}", error);
        m_material->release();
        m_material.reset();

        // The plain shader failed too: no effects can be drawn.
        if (!m_shader.build("effect", shaders::effect_vert, original_fragment, error)) {
            return false;
        }

        m_pair_shader = false;
        m_effect_vertices_deformed = false;
        error.clear();
    }

    return true;
}

bool EffectRenderer::quad_shader_needed() const {
    const auto plain = m_material ? m_material->quad_fragment_source() : std::nullopt;

    // A plain source that differs from the full one, or a material vertex stage, needs its own
    // program.
    return plain
           && (*plain != m_material->fragment_source() || !m_material->vertex_source().empty());
}

bool EffectRenderer::quads_read_pairs() const {
    // The quads' own shader always reads pairs; else m_shader draws them.
    if (m_quad_shader.id() && render_opt::enabled(render_opt::Opt::EffectQuadShader)) {
        return true;
    }

    return m_pair_shader;
}

void EffectRenderer::build_quad_shader(const std::string& original_fragment, std::string& error) {
    // Only a material can have a plain quad source.
    if (!m_material) {
        return;
    }

    // The quads' own program reads the pair runs' second texture, as the plain effect shader does.
    if (quad_shader_needed()) {
        const auto quad_fragment = effect_sources::with_define(
            effect_sources::fragment(original_fragment, *m_material->quad_fragment_source()),
            "OPENRAC_EFFECT_PAIR"
        );
        const auto quad_vertex =
            effect_sources::with_define(std::string(shaders::effect_vert), "OPENRAC_EFFECT_PAIR");

        // Without the quad shader the quads keep the material's full shader.
        if (!m_quad_shader.build("effect quads", quad_vertex, quad_fragment, error)) {
            log::warn("Original effect quad shader retained: {}", error);
            error.clear();
        }
    }
}

void EffectRenderer::build_tested_shader(const std::string& tested_fragment, std::string& error) {
    std::string tested = tested_fragment;
    std::string tested_vertex(shaders::effect_vert);

    // The tested quads take the material's sources too, the plain ones when the quad shader
    // uses them.
    if (m_material) {
        const auto plain = m_material->quad_fragment_source();

        m_test_plain = plain && m_quad_shader.id();
        tested_vertex =
            effect_sources::vertex(m_test_plain ? std::string{} : m_material->vertex_source());
        tested = effect_sources::fragment(
            std::move(tested), m_test_plain ? *plain : m_material->fragment_source()
        );
    }

    // Without the tested shader the quads are drawn with no alpha test.
    if (!m_test_shader.build("effect tested quads", tested_vertex, tested, error)) {
        log::warn("Effect quads keep no alpha test: {}", error);
        m_test_shader.release();
        m_test_plain = false;
        error.clear();
    }
}

void EffectRenderer::build_untextured_shader(std::string& error) {
    auto untextured = effect_sources::untextured();

    const auto untextured_vertex =
        effect_sources::vertex(m_material ? m_material->vertex_source() : std::string{});

    // A material's fragment source is added to the untextured shader too.
    if (m_material) {
        untextured = effect_sources::fragment(std::move(untextured), m_material->fragment_source());
    }

    // Without this shader the effect lines are not drawn.
    if (!m_untextured_shader.build("effect untextured", untextured_vertex, untextured, error)) {
        log::warn("Effect lines are not drawn: {}", error);
        m_untextured_shader.release();
        error.clear();
    }
}

void EffectRenderer::bind_vertex_stream(unsigned vao, std::size_t first) {
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
    constexpr auto kStride = static_cast<GLsizei>(sizeof(Vertex));
    const auto offset = first * sizeof(Vertex);

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(
        0,
        3,
        GL_FLOAT,
        GL_FALSE,
        kStride,
        // NOLINTNEXTLINE(performance-no-int-to-ptr): GL takes the buffer offset as a pointer
        reinterpret_cast<const void*>(offset + offsetof(Vertex, x))
    );
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(
        1,
        2,
        GL_FLOAT,
        GL_FALSE,
        kStride,
        // NOLINTNEXTLINE(performance-no-int-to-ptr): GL takes the buffer offset as a pointer
        reinterpret_cast<const void*>(offset + offsetof(Vertex, s))
    );
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(
        2,
        4,
        GL_UNSIGNED_BYTE,
        GL_TRUE,
        kStride,
        // NOLINTNEXTLINE(performance-no-int-to-ptr): GL takes the buffer offset as a pointer
        reinterpret_cast<const void*>(offset + offsetof(Vertex, r))
    );

    // The pair byte, for the shaders that read it. A material's vertex stage may take location 3
    // (the water's), so the byte has the next one.
    glEnableVertexAttribArray(kPairLocation);
    glVertexAttribPointer(
        kPairLocation,
        1,
        GL_UNSIGNED_BYTE,
        GL_TRUE,
        kStride,
        // NOLINTNEXTLINE(performance-no-int-to-ptr): GL takes the buffer offset as a pointer
        reinterpret_cast<const void*>(offset + offsetof(Vertex, pair))
    );
}

void EffectRenderer::reserve_quad_indices(std::size_t quads) {
    // The index buffer already covers this many quads.
    if (quads <= m_quad_capacity) {
        return;
    }

    const auto capacity = std::max(quads, m_quad_capacity * 2);
    std::vector<std::uint32_t> indices;

    indices.reserve(capacity * 6);

    // Two triangles a quad, over its four vertices.
    for (std::size_t quad = 0; quad < capacity; ++quad) {
        const auto first = static_cast<std::uint32_t>(quad * 4);

        // The triangles' corners: 0 1 2 and 1 2 3, as the quad's strip order has them.
        for (const unsigned corner : {0u, 1u, 2u, 1u, 2u, 3u}) {
            indices.push_back(first + corner);
        }
    }

    glBindVertexArray(m_quad_vao);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_quad_indices);
    glBufferData(
        GL_ELEMENT_ARRAY_BUFFER,
        static_cast<GLsizeiptr>(indices.size() * sizeof(indices[0])),
        indices.data(),
        GL_STATIC_DRAW
    );
    m_quad_capacity = capacity;
}

void EffectRenderer::use_shader(Shader& shader, const Mat4& view_projection, const Mat4& view) {
    m_active_shader = &shader;
    m_colour_reads_ready = false;
    shader.use();
    m_view_projection = shader.uniform("view_projection");
    m_textured = shader.uniform("textured");
    m_tcc = shader.uniform("tcc");
    m_tfx = shader.uniform("tfx");
    m_tex_alpha_scale = shader.uniform("tex_alpha_scale");
    m_fog_enable = shader.uniform("fog_enable");
    m_view = shader.uniform("view");
    m_fog_colour = shader.uniform("fog_colour");
    m_fog_line = shader.uniform("fog_line");
    m_source_scale = shader.uniform("source_scale");
    m_source_fix = shader.uniform("source_fix");
    m_alpha_test = shader.uniform("alpha_test");
    m_alpha_ref = shader.uniform("alpha_ref");
    m_alpha_keep_failing = shader.uniform("alpha_keep_failing");
    m_near_cut = shader.uniform("near_cut");
    glUniform1i(m_near_cut, m_quads_near_cut ? 1 : 0);
    glUniformMatrix4fv(m_view_projection, 1, GL_FALSE, view_projection.data());
    glUniformMatrix4fv(m_view, 1, GL_FALSE, view.data());
    glUniform1i(m_fog_enable, 0);
    glUniform1i(m_alpha_test, 0);
    glUniform1i(m_textured, &shader == &m_untextured_shader ? 0 : 1);
    m_applied = AppliedState{};
}

void EffectRenderer::prepare_colour_reads() {
    // Per-material textures stay backend-owned; shared lighting and refraction inputs stay fixed
    // for this shader phase.
    if (m_colour_reads_ready) {
        return;
    }

    const auto reads = graphics_shader_reads("effect colour inputs");

    // The reads could not be ordered before the draws: the pass fails with that error.
    if (!reads) {
        throw std::runtime_error(reads.error().message);
    }

    m_colour_reads_ready = true;
}

// Collect material meshes before drawing effects so providers can snapshot the untouched scene.
bool EffectRenderer::draws_quads(const FrameInput& input) const {
    // The opaque and sky parts draw the quads they own; the liquids none; the rest all there are.
    if (m_part == EffectPart::Opaque || m_part == EffectPart::Sky) {
        return std::ranges::any_of(input.effects, [&](const EffectQuad& q) {
            return draws(q, input);
        });
    }

    return m_part != EffectPart::Liquids && !input.effects.empty();
}

void EffectRenderer::prepare_material(const FrameInput& input) {
    // Without a material there is nothing to prepare.
    if (!m_material) {
        return;
    }

    const profiling::Zone prepare("Effects material prepare");
    const auto setup = run_surface_setup([this, &input] { m_material->prepare(input); });

    // Simulation may borrow stack-owned transfer callbacks and must complete synchronously.
    if (!setup) {
        throw std::runtime_error(setup.error().message);
    }
}

void EffectRenderer::begin_colour_pass(const FrameInput& input, const RenderState& state) {
    m_texture_filter = input.texture_filter;
    const Mat4 view_projection = multiply(input.camera.projection, input.camera.view);

    use_shader(m_shader, view_projection, input.camera.view);
    glBindFramebuffer(GL_FRAMEBUFFER, state.target.framebuffer);
    glViewport(0, 0, state.target.width, state.target.height);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GEQUAL);  // reversed depth
    glBindVertexArray(m_vao);
    glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
    glActiveTexture(GL_TEXTURE0);
}

EffectRenderer::Vertex EffectRenderer::vertex_of(const EffectVertex& e) {
    return Vertex{
        e.x,
        e.y,
        e.z,
        e.s,
        e.t,
        static_cast<std::uint8_t>(e.rgba & 0xFF),
        static_cast<std::uint8_t>((e.rgba >> 8) & 0xFF),
        static_cast<std::uint8_t>((e.rgba >> 16) & 0xFF),
        static_cast<std::uint8_t>(e.rgba >> 24)
    };
}

void EffectRenderer::append_strip_triangles(
    const EffectStrip& strip, const FrameInput& input, const RenderState& state
) {
    // A strip that samples an off-screen target the 2D path drew takes the target's
    // coordinates, as the quads below do. Up Your Arsenal's heat haze is such a strip: the
    // Galactic Rangers' dropship's thrusters on Veldin, drawn through the frame copy
    // (effect texture -1) and blended in by the destination alpha a mask strip wrote
    // (seen in game code: fx_strip).
    // A frame-copy strip samples the pass's native snapshot of the target instead
    // (frame_copy_st), never the chip's copy the 2D path may have drawn at its block.
    const bool target = !strip.native && !strip.frame_copy && offscreen_texture(strip.tex0, 0) != 0;
    const bool cut = !target && cut_strip(strip, input);

    // A strip the VU would cut takes the triangles the cut left.
    if (cut) {
        // The cut triangles go in as they are.
        for (const EffectVertex& e : m_cut_vertices) {
            m_vertices.push_back(vertex_of(e));
        }
    }

    // An uncut strip is split into its triangles, three vertices each.
    for (std::uint32_t k = 0; !cut && k + 2 < strip.count; ++k) {
        // The three corners of triangle k.
        for (std::uint32_t c = 0; c < 3; ++c) {
            Vertex v = vertex_of(input.strip_vertices[strip.first + k + c]);

            // Frame-copy and off-screen target strips take that texture's coordinates.
            if (strip.frame_copy) {
                const auto [s, t] = frame_copy_st(v.s, v.t, state.target.picture_scale_x);
                v.s = s;
                v.t = t;
            } else if (target) {
                // An off-screen target's coordinates are over the target texture.
                const auto [s, t] = offscreen_target_st(strip.tex0, v.s, v.t);
                v.s = s;
                v.t = t;
            }

            m_vertices.push_back(v);
        }
    }
}

void EffectRenderer::append_strips(
    const FrameInput& input,
    const RenderState& state,
    std::vector<int>& strip_counts,
    std::vector<std::optional<EffectMesh>>& material_meshes
) {
    // Each strip in range that this part draws goes into the shared buffer as triangles.
    for (const EffectStrip& strip : input.strips) {
        // A strip with too few vertices, past the vertex list, or drawn by another part is skipped.
        if (strip.count < 3
            || static_cast<std::size_t>(strip.first) + strip.count > input.strip_vertices.size()
            || !draws(strip, input)) {
            continue;
        }

        const auto start = m_vertices.size();

        auto mesh =
            m_material
                ? m_material->mesh(
                      strip, std::span(input.strip_vertices).subspan(strip.first, strip.count)
                  )
                : std::nullopt;

        // Resident material meshes never enter the core's expanded vertex upload.
        if (!mesh) {
            append_strip_triangles(strip, input, state);
        }

        material_meshes.push_back(mesh);
        strip_counts.push_back(static_cast<GLsizei>(m_vertices.size() - start));
    }
}

namespace {
// A single-sample pixel can only be covered when its centre lies in the projected quad's
// rectangle. Bound shader float rounding too, including cancellation in a large world.
bool quad_covers_sample(const EffectQuad& q, const Mat4& clip, const RenderTarget& target) {
    std::array<double, 2> low{1e30, 1e30}, high{-1e30, -1e30};
    const std::array extent{target.width, target.height};
    constexpr double rounding = 4.0 * std::numeric_limits<float>::epsilon();
    constexpr double margin = .25;
    for (const auto& corner : q.corner) {
        const auto project = [&](unsigned row) {
            const double x = double(clip[row]) * corner[0];
            const double y = double(clip[row + 4]) * corner[1];
            const double z = double(clip[row + 8]) * corner[2];
            const double t = clip[row + 12];
            return std::pair{
                x + y + z + t, rounding * (std::abs(x) + std::abs(y) + std::abs(z) + std::abs(t))
            };
        };
        const auto [w, w_error] = project(3);
        if (!(w - w_error > 1e-6) || !std::isfinite(w)) {
            return true;
        }
        for (unsigned axis = 0; axis < 2; ++axis) {
            const auto [coordinate, error] = project(axis);
            const double ndc = coordinate / w;
            const double ndc_error = (error + std::abs(ndc) * w_error) / (w - w_error);
            const double pixel = (ndc * .5 + .5) * extent[axis];
            const double padding = margin + ndc_error * .5 * extent[axis];
            if (!std::isfinite(pixel) || !std::isfinite(padding)) {
                return true;
            }
            low[axis] = std::min(low[axis], pixel - padding);
            high[axis] = std::max(high[axis], pixel + padding);
        }
    }
    for (unsigned axis = 0; axis < 2; ++axis) {
        const double first = std::max(0., std::ceil(low[axis] - .5));
        const double last = std::min(double(extent[axis] - 1), std::floor(high[axis] - .5));
        if (first > last) {
            return false;
        }
    }
    return true;
}
}  // namespace

void EffectRenderer::push_quad_piece(std::span<const EffectVertex, 4> corners, std::uint8_t pair) {
    constexpr std::array kCorners{0, 1, 2, 1, 2, 3};
    constexpr std::array kIndexedCorners{0, 1, 2, 3};

    const std::span<const int> order =
        m_quad_indices ? std::span<const int>(kIndexedCorners) : std::span<const int>(kCorners);

    // The strip's two triangles, 0-1-2 and 1-2-3 (the faces are not culled).
    for (const int k : order) {
        const EffectVertex& v = corners[static_cast<std::size_t>(k)];

        m_vertices.push_back(
            {v.x,
             v.y,
             v.z,
             v.s,
             v.t,
             static_cast<std::uint8_t>(v.rgba & 0xFF),
             static_cast<std::uint8_t>((v.rgba >> 8) & 0xFF),
             static_cast<std::uint8_t>((v.rgba >> 16) & 0xFF),
             static_cast<std::uint8_t>(v.rgba >> 24),
             pair}
        );
    }
}

void EffectRenderer::append_quads(
    const FrameInput& input,
    const RenderState& state,
    const std::vector<QuadPair>& quad_pairs,
    const std::vector<bool>& quad_visible
) {
    const Mat4 clip = multiply(input.camera.projection, input.camera.view);
    // A material that moves vertices in the shader is cut by GL, as the CPU cannot see the move.
    const bool cut = !m_material || m_material->vertex_source().empty();

    m_quad_pieces.assign(input.effects.size(), 1);
    m_quad_piece_total = 0;

    // Each quad this part draws goes into the buffer after the strips.
    for (std::size_t i = 0; i < input.effects.size(); ++i) {
        const EffectQuad& q = input.effects[i];

        // A quad drawn by another part, or with no visible sample, is skipped.
        if (!draws(q, input) || (!quad_visible.empty() && !quad_visible[i])) {
            continue;
        }

        // A quad on its pair run's second texture samples it (Vertex::pair).
        const bool second =
            !quad_pairs.empty() && quad_pairs[i].second != 0 && q.tbp == quad_pairs[i].second;
        const std::uint8_t pair = second ? 0xFF : 0;
        // A quad that samples an off-screen target the 2D path drew (g_offscreen_textures): its
        // coordinates over the TEX0's size become the target texture's (offscreen_target_st).
        // A native quad's image is its own, whatever its zero words would name.
        // A frame-copy quad samples the pass's native snapshot (frame_copy_st) instead.
        const bool target = !q.native && !q.frame_copy && offscreen_texture(q.tex0, q.tbp) != 0;
        std::array<EffectVertex, 4> corners{};

        // Each corner with the ST it samples at.
        for (std::size_t k = 0; k < 4; ++k) {
            std::array<float, 2> st{q.st[k][0], q.st[k][1]};

            // A frame copy and an offscreen target read their texture at places of their own.
            if (q.frame_copy) {
                st = frame_copy_st(q.st[k][0], q.st[k][1], state.target.picture_scale_x);
            } else if (target) {
                st = offscreen_target_st(q.tex0, q.st[k][0], q.st[k][1]);
            }

            corners[k] = {q.corner[k][0], q.corner[k][1], q.corner[k][2], st[0], st[1], q.rgba[k]};
        }

        m_cut_quad.clear();

        // A quad with only some corners behind the eye is cut here, else it goes in whole.
        if (cut && clip_quad_near(clip, corners, m_cut_quad)) {
            m_quad_pieces[i] = static_cast<std::uint8_t>(m_cut_quad.size() / 4);

            // Each piece of the cut quad.
            for (std::size_t at = 0; at < m_cut_quad.size(); at += 4) {
                push_quad_piece(std::span<const EffectVertex, 4>(m_cut_quad.data() + at, 4), pair);
            }
        } else {
            push_quad_piece(corners, pair);
        }

        m_quad_piece_total += m_quad_pieces[i];
    }
}

void EffectRenderer::upload_vertices(bool quads) {
    // Optional material uploads may bind their own ARRAY_BUFFER. Restore the
    // core stream before writing the expanded strips/quads into it.
    glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
    glBufferData(
        GL_ARRAY_BUFFER,
        static_cast<GLsizeiptr>(m_vertices.size() * sizeof(Vertex)),
        m_vertices.data(),
        GL_STREAM_DRAW
    );

    // The index buffer must cover every quad before the quads are drawn indexed.
    if (quads && m_quad_indices) {
        reserve_quad_indices(m_quad_piece_total);
    }
}

EffectRenderer::PreparedEffects EffectRenderer::prepare_geometry(
    const FrameInput& input, RenderState& state, bool quads
) {
    m_vertices.clear();
    std::vector<GLsizei> strip_counts;
    std::vector<std::optional<EffectMesh>> material_meshes;

    append_strips(input, state, strip_counts, material_meshes);

    // The material uploads its meshes, then the core shader is bound again.
    if (m_material) {
        m_material->upload_meshes();
        m_shader.use();
    }

    const std::size_t quads_from = m_vertices.size();

    std::vector<QuadPair> quad_pairs = quads ? pair_quads(input, state) : std::vector<QuadPair>{};
    std::vector<bool> quad_visible;
    // Enhanced world depth is a single-sample attachment. Only cull the translucent
    // particle part; opaque prepass coverage and sky/frame-copy effects stay on their own path.
    const bool plain_quads =
        !m_effect_vertices_deformed
        || (m_quad_shader.id() && render_opt::enabled(render_opt::Opt::EffectQuadShader)
            && (!m_test_shader.id() || m_test_plain));
    if (quads && m_part == EffectPart::Rest && enhanced_rendering_available() && plain_quads
        && state.target.depth_texture && !state.target.resolve_framebuffer && state.target.width > 0
        && state.target.height > 0) {
        quad_visible.assign(input.effects.size(), true);
        const auto clip = multiply(input.camera.projection, input.camera.view);
        unsigned rejected = 0;
        for (std::size_t i = 0; i < input.effects.size(); ++i) {
            const auto& q = input.effects[i];
            // A material's untextured shader may still move its vertices.
            if (!q.sky && !q.frame_copy && !(m_effect_vertices_deformed && q.untextured)
                && draws(q, input) && !quad_covers_sample(q, clip, state.target)) {
                quad_visible[i] = false;
                ++rejected;
            }
        }
        stats::gauge("effect quads zero coverage", double(rejected));
    }

    // The quads go in after the strips, when this part draws any. Texture uploads
    // still follow the entire captured list, even when geometry has no visible sample.
    if (quads) {
        append_quads(input, state, quad_pairs, quad_visible);
        stats::gauge(
            "effect quad vertex bytes", double((m_vertices.size() - quads_from) * sizeof(Vertex))
        );
    }

    upload_vertices(quads);

    return PreparedEffects{
        std::move(strip_counts),
        std::move(material_meshes),
        quads_from,
        quads,
        std::move(quad_pairs),
        std::move(quad_visible)
    };
}

void EffectRenderer::render(const FrameInput& input, RenderState& state) {
    const bool quads = draws_quads(input);

    const bool any = quads || std::ranges::any_of(input.strips, [&](const EffectStrip& strip) {
                         return draws(strip, input);
                     });

    // A material prepares its meshes before any effect draws, so it sees the scene untouched.
    prepare_material(input);

    // Nothing to draw this pass: the material still closes its pass.
    if (!any) {
        // The material's pass ends even when no effect is drawn.
        if (m_material) {
            m_material->finish_pass();
        }

        return;
    }

    begin_colour_pass(input, state);

    // Every strip and quad as triangles in one buffer, sent once; consecutive ones with the same GS
    // state are then one draw. A frame has hundreds to thousands of them (particles, glows), and
    // a draw each, with its own buffer and state, cost more than the rest of the frame on a phone.
    // The triangles keep their order, so what is blended over what does not change.
    std::optional<profiling::Zone> geometry;

    geometry.emplace("Effects geometry setup");
    PreparedEffects effects = prepare_geometry(input, state, quads);

    geometry.reset();

    auto prepared = std::make_shared<const PreparedEffects>(std::move(effects));

    record_colour(input, state, prepared);
}

bool EffectRenderer::cut_strip(const EffectStrip& strip, const FrameInput& input) {
    // Only a strip the VU cuts, and no frame copy, is cut here.
    if (!strip.vu_cut || strip.frame_copy) {
        return false;
    }

    m_cut_vertices.clear();

    // Each triangle of the strip is clipped against the strip's VU clip planes.
    for (std::uint32_t k = 0; k + 2 < strip.count; ++k) {
        const auto* at = &input.strip_vertices[strip.first + k];

        clip_strip_triangle(strip.vu_clip, {at[0], at[1], at[2]}, m_cut_vertices);
    }

    return true;
}

void EffectRenderer::append_depth_strips(const FrameInput& input) {
    // The strips this part draws, as triangles with only a position.
    for (const EffectStrip& strip : input.strips) {
        // A strip drawn by another part is skipped.
        if (!draws(strip, input)) {
            continue;
        }

        // The same triangles as the colour pass: a depth the game never draws hides the rest.
        const bool target =
            !strip.native && !strip.frame_copy && offscreen_texture(strip.tex0, 0) != 0;

        // A strip the VU would cut gives the triangles the cut left.
        if (!target && cut_strip(strip, input)) {
            // The cut triangles go in with only a position.
            for (const EffectVertex& v : m_cut_vertices) {
                m_vertices.push_back({v.x, v.y, v.z, 0, 0, 0, 0, 0, 0});
            }

            continue;
        }

        // An uncut strip is split into its triangles.
        for (std::uint32_t k = 0; k + 2 < strip.count; ++k) {
            // The three corners of triangle k, position only.
            for (const auto& v : input.strip_vertices.subspan(strip.first + k, 3)) {
                m_vertices.push_back({v.x, v.y, v.z, 0, 0, 0, 0, 0, 0});
            }
        }
    }
}

void EffectRenderer::append_depth_quads(const FrameInput& input, RenderState& state) {
    // The quads this part draws, after the strips.
    for (const EffectQuad& q : input.effects) {
        // A quad drawn by another part is skipped.
        if (!draws(q, input)) {
            continue;
        }

        auto tex = gs::Tex0::decode(q.tex0);

        // A quad with its own block samples there, and its palette at its own CLUT block.
        if (q.tbp != 0) {
            tex.tbp0 = q.tbp;
            tex.cbp = q.cbp;
        }

        // Colour skips unresolved quads. A page transferred during colour is only safe to
        // prepass once the texture is resident.
        if (state.textures.resolve(tex, {0, false, 0x80}) == state.textures.placeholder()) {
            continue;
        }

        // Two triangles a quad, 0 1 2 and 1 2 3.
        for (const int corner : {0, 1, 2, 1, 2, 3}) {
            const auto& v = q.corner[corner];

            m_vertices.push_back({v[0], v[1], v[2], 0, 0, 0, 0, 0, 0});
        }
    }
}

void EffectRenderer::bind_depth_pass(const FrameInput& input) {
    const Mat4 view_projection = multiply(input.camera.projection, input.camera.view);

    m_depth_shader.use();
    glUniformMatrix4fv(
        m_depth_shader.uniform("view_projection"), 1, GL_FALSE, view_projection.data()
    );
    glUniformMatrix4fv(m_depth_shader.uniform("view"), 1, GL_FALSE, input.camera.view.data());
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GEQUAL);
    glDepthMask(GL_TRUE);
    glBindVertexArray(m_vao);
    glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
    glBufferData(
        GL_ARRAY_BUFFER,
        static_cast<GLsizeiptr>(m_vertices.size() * sizeof(Vertex)),
        m_vertices.data(),
        GL_STREAM_DRAW
    );
}

void EffectRenderer::draw_depth(const FrameInput& input, RenderState& state, GLint quad_start) {
    const auto draw = [&](GLint first, GLsizei count) {
        glDrawArrays(GL_TRIANGLES, first, count);
        ++state.stats.draw_calls;
        state.stats.triangles += count / 3;
    };
    const RasterBuffer geometry{m_vbo, m_vertices.size() * sizeof(Vertex)};
    const auto reads = raster_reads("depth prepass effect inputs", {{&geometry, 1}});

    // The reads could not be ordered before the draws: the pass fails with that error.
    if (!reads) {
        throw std::runtime_error(reads.error().message);
    }

    // Depth clamp keeps quads past the far plane (the GS has none) and strips nearer than the
    // near plane; effect.vert's clip distance cuts each where it should (near_cut).
    // Vulkan cuts at the distances the shader writes without being asked.
    const bool cut = gl::clip_distance_available();

    // Turn the clip distance on only where the driver has it.
    if (cut) {
        glEnable(GL_CLIP_DISTANCE0);
    }

    const bool clamp =
        !input.depth_clamp && gl::depth_clamp_available() && (cut || gl::is_vulkan());

    // Turn the depth clamp on when the frame has not and the driver has it.
    if (clamp) {
        glEnable(GL_DEPTH_CLAMP);
    }

    const GLint near_cut = m_depth_shader.uniform("near_cut");

    // The strips, before quad_start, are drawn with the near cut off.
    if (quad_start != 0) {
        glUniform1i(near_cut, 0);
        draw(0, quad_start);
    }

    // The quads, after quad_start, are drawn with the near cut on.
    if (quad_start < static_cast<GLint>(m_vertices.size())) {
        glUniform1i(near_cut, 1);
        draw(quad_start, static_cast<GLsizei>(m_vertices.size()) - quad_start);
    }

    // Put the clip distance back as it was.
    if (cut) {
        glDisable(GL_CLIP_DISTANCE0);
    }

    // Put the depth clamp back as it was.
    if (clamp) {
        glDisable(GL_DEPTH_CLAMP);
    }

    glBindVertexArray(0);
}

void EffectRenderer::render_depth(const FrameInput& input, RenderState& state) {
    // Only the opaque part draws a depth prepass, and only when opaque effects are on.
    if (m_part != EffectPart::Opaque || !input.opaque_effects) {
        return;
    }

    m_vertices.clear();
    append_depth_strips(input);

    const auto quad_start = static_cast<GLint>(m_vertices.size());

    append_depth_quads(input, state);

    // Nothing to draw into the depth buffer.
    if (m_vertices.empty()) {
        return;
    }

    bind_depth_pass(input);
    draw_depth(input, state, quad_start);
}

bool EffectRenderer::draws_frame_copy(const FrameInput& input) const {
    const auto strip_copy = [&](const EffectStrip& strip) {
        return strip.frame_copy && strip.count >= 3
               && static_cast<std::size_t>(strip.first) + strip.count <= input.strip_vertices.size()
               && draws(strip, input);
    };
    const auto quad_copy = [&](const EffectQuad& quad) {
        return quad.frame_copy && draws(quad, input);
    };
    return std::ranges::any_of(input.strips, strip_copy)
           || std::ranges::any_of(input.effects, quad_copy);
}

unsigned EffectRenderer::snapshot_frame_copy(const RenderTarget& target) {
    // An empty target has nothing to copy.
    if (target.width <= 0 || target.height <= 0) {
        return 0;
    }

    // The chip copied the frame as drawn when the first strip asked for it (GetEffectTex -1),
    // the world and what the callbacks drew before: the target as drawn so far, at its own size.
    if (m_frame_copy.width() != target.width || m_frame_copy.height() != target.height) {
        std::string error;

        // Without the copy's texture there is no frame copy: put the target back and give up.
        if (!m_frame_copy.create_colour(target.width, target.height, error)) {
            log::warn("Effect frame copy unavailable: {}", error);
            glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
            return 0;
        }
    }

    glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
    GLint samples = 1;

    glGetIntegerv(GL_SAMPLES, &samples);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, target.framebuffer);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_frame_copy.id());
    const int width = target.width;
    const int height = target.height;

    const auto copied = colour_snapshot(
        target,
        m_frame_copy.id(),
        std::max(1, samples),
        [width, height](bool depth) {
            // Only the colour is copied; the snapshot asks for no depth.
            if (!depth) {
                glBlitFramebuffer(
                    0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST
                );
            }
        },
        SnapshotAttachments::Colour
    );
    glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);

    // Without the copy the strips that read it are left out.
    if (!copied) {
        log::warn("Effect frame copy failed: {}", copied.error().message);
        return 0;
    }

    return m_frame_copy.colour_texture();
}

void EffectRenderer::bind_target(
    unsigned target,
    const gs::Tex0& tex0,
    std::uint64_t tex1_bits,
    std::uint64_t clamp_bits,
    std::uint64_t alpha_bits
) {
    // The target is bound again only when it or the clamp changed since the last draw.
    if (m_applied.texture != kOffscreenHandle || m_applied.offscreen != target
        || clamp_bits != m_applied.clamp_bits) {
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, target);
        glUniform1i(m_active_shader->uniform("upscaled_texture_colours_ready"), 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        m_applied.texture = kOffscreenHandle;
        m_applied.offscreen = target;
        m_applied.clamp_bits = clamp_bits;
        m_applied.tex1_bits = tex1_bits;
    }

    apply_colour_state(tex0, 0.5f, alpha_bits);
}

TextureHandle EffectRenderer::resolve_texture(
    const gs::Tex0& tex0, std::uint64_t tex0_bits, RenderState& state
) {
    const gs::Texa texa{0, false, 0x80};
    TextureHandle texture = 0;

    {
        const profiling::Zone resolve("Effects texture resolve");
        texture = state.textures.resolve(tex0, texa);
    }

    // At debug level each effect texture is logged once, the first time it is drawn.
    if (log::level() <= log::Level::Debug) {
        static std::set<std::uint64_t> seen;

        // A TEX0 not seen before.
        if (seen.insert(tex0_bits).second) {
            const Rgba8Image& image = state.textures.image(texture);

            log::debug(
                "effect texture {:#x}: block {:#x}, {}x{}, {}{}",
                tex0_bits,
                tex0.tbp0,
                image.width,
                image.height,
                state.textures.name(texture),
                texture == state.textures.placeholder() ? " (placeholder)" : ""
            );
        }
    }

    return texture;
}

void EffectRenderer::bind_pool_texture(
    TextureHandle texture, std::uint64_t tex1_bits, std::uint64_t clamp_bits, RenderState& state
) {
    // The filter and the wrap are the bound texture's own state (glTexParameteri): set again for
    // each texture bound, not only when the bits change, or a second texture with the same bits
    // keeps the filter it had (the sea's second layer on Pokitaru). The wrap is set by the bind
    // (TexturePool::set_wrap), the filter here.
    const bool rebound = texture != m_applied.texture || clamp_bits != m_applied.clamp_bits;
    // A strip whose TEX1 asks for mip levels (the water planes' surface, tiled across the world)
    // gets a chain made natively from the picture; the UI's and the quads' textures keep one level.
    const bool mipmapped = gs::Tex1::decode(tex1_bits).mipmapped();
    bool chain_made = false;

    // The first time a mipmapped strip draws its texture, the pool makes the chain.
    if (mipmapped && !state.textures.has_mipmaps(texture)) {
        chain_made = state.textures.ensure_mipmaps(texture);  // its GL texture is made anew
    }

    // A texture bound anew, or remade with a chain, takes its wrap and colours again.
    if (rebound || chain_made) {
        const auto wrap = gs::Clamp::decode(clamp_bits);

        state.textures.bind_upscaled_texture_colours(
            texture,
            *m_active_shader,
            m_texture_filter,
            wrap.wms == gs::Wrap::Repeat,
            wrap.wmt == gs::Wrap::Repeat
        );
    }

    m_applied.texture = texture;

    // The filter is set when the texture, its chain or TEX1 changed.
    if (rebound || chain_made || tex1_bits != m_applied.tex1_bits) {
        const gs::Tex1 tex1 = gs::Tex1::decode(tex1_bits);

        glTexParameteri(
            GL_TEXTURE_2D,
            GL_TEXTURE_MAG_FILTER,
            static_cast<GLint>(tex1.mmag ? GL_LINEAR : GL_NEAREST)
        );
        const bool linear_min = tex1.mmin == 1 || tex1.mmin == 4 || tex1.mmin == 5;
        const bool chain = tex1.mipmapped() && state.textures.has_mipmaps(texture);

        glTexParameteri(
            GL_TEXTURE_2D,
            GL_TEXTURE_MIN_FILTER,
            static_cast<GLint>(minify_filter(chain, linear_min))
        );
        m_applied.tex1_bits = tex1_bits;
        m_applied.clamp_bits = clamp_bits;
    }
}

// NOLINTNEXTLINE(readability-function-size): internal API with eight inputs, kept for its callers
bool EffectRenderer::apply(
    std::uint64_t tex0_bits,
    std::uint64_t tex1_bits,
    std::uint64_t clamp_bits,
    std::uint64_t alpha_bits,
    RenderState& state,
    std::uint32_t tbp,
    std::uint32_t cbp,
    std::optional<unsigned> frame_copy
) {
    const profiling::Zone trace("Effects state setup");
    gs::Tex0 tex0 = gs::Tex0::decode(tex0_bits);

    // A quad with its own block samples there, and its palette at its own CLUT block.
    if (tbp != 0) {
        tex0.tbp0 = tbp;
        tex0.cbp = cbp;
    }

    // The game's frame copy: the pass's native snapshot of the target (snapshot_frame_copy), or,
    // without one, nothing (the strip is left out rather than drawn from the chip's copy).
    // Otherwise an off-screen target the 2D path drew, sampled from the texture it was drawn in.
    const unsigned target = frame_copy ? *frame_copy : offscreen_texture(tex0_bits, tbp);

    // A frame copy with no snapshot is left out.
    if (frame_copy && target == 0) {
        return false;
    }

    // A target texture is bound as it is, clamped and linear, in place of a pool texture.
    if (target != 0) {
        bind_target(target, tex0, tex1_bits, clamp_bits, alpha_bits);
        return true;
    }

    const TextureHandle texture = resolve_texture(tex0, tex0_bits, state);

    bind_pool_texture(texture, tex1_bits, clamp_bits, state);
    apply_colour_state(
        tex0, state.textures.alpha_scale(texture) == AlphaScale::Full ? 0.5f : 1.0f, alpha_bits
    );

    return texture != state.textures.placeholder();
}

bool EffectRenderer::pairs_allowed(const FrameInput& input, RenderState& state) const {
    static const bool& pairs_off = stats::probe(
        "OPENRAC_EFFECT_PAIRS_OFF", "Reference: effect quads of two textures in turn, a draw each"
    );

    // Only where the quads' shader reads pairs in the declared quad pass (draw_prepared), and
    // tex_T0 is sampled as it lies (no upscaled colours, which only the first texture has).
    return !(
        pairs_off || !quads_read_pairs() || m_part == EffectPart::Opaque || texture_pack::dumping()
        || (input.texture_filter != TextureFilter::Normal
            && state.textures.has_upscaled_texture_colours())
    );
}

std::optional<TextureHandle> EffectRenderer::own_texture(const EffectQuad& q, RenderState& state) {
    // Untextured quads, GS blocks, and off-screen targets are not the quad's own texture.
    if (q.untextured || q.tbp <= 0x3FFF || offscreen_texture(q.tex0, q.tbp) != 0) {
        return std::nullopt;
    }

    // An alpha-tested quad is drawn by m_test_shader.
    if (q.registers) {
        const gs::Test t = gs::Test::decode(q.test);

        // A test that may drop pixels: the quad is not paired.
        if (t.ate && t.atst != gs::AlphaTest::Always && t.atst != gs::AlphaTest::Never) {
            return std::nullopt;
        }
    }

    const auto placed = state.textures.placed(q.tbp);

    // Only a placed texture that does not animate can be paired.
    if (!placed || state.textures.animated(*placed)) {
        return std::nullopt;
    }

    return placed;
}

void EffectRenderer::close_pair_run(PairRun& run, std::span<const EffectQuad> effects) {
    // A run with two textures becomes a pair run; a run of one keeps its plain draws.
    if (run.textures[1] != 0) {
        // Every quad of the run gets the run's two textures.
        for (const std::size_t i : run.quads) {
            run.pairs[i] = {run.textures[0], run.textures[1], effects[run.quads.front()].tex0};
        }
    }

    run.quads.clear();
    run.textures = {};
}

bool EffectRenderer::grow_pair_runs(
    const FrameInput& input, RenderState& state, PairRun& run
) const {
    bool any = false;

    // Grow runs of quads in draw order, each with at most two textures and one GS state.
    for (std::size_t i = 0; i < input.effects.size(); ++i) {
        const EffectQuad& q = input.effects[i];

        // A quad this pass does not draw does not end a batch either.
        if (!draws(q, input)) {
            continue;
        }

        const auto texture = own_texture(q, state);

        // A quad without its own texture ends the run and joins none.
        if (!texture) {
            close_pair_run(run, input.effects);
            continue;
        }

        const bool joins =
            !run.quads.empty() && same_quad_state(input.effects[run.quads.front()], q)
            && (q.tbp == run.textures[0] || q.tbp == run.textures[1]
                || (run.textures[1] == 0 && state.textures.alpha_scale(*texture) == run.scale));

        // A quad that cannot join starts a new run with its texture first.
        if (!joins) {
            close_pair_run(run, input.effects);
            run.textures[0] = q.tbp;
            run.scale = state.textures.alpha_scale(*texture);
        } else if (q.tbp != run.textures[0] && run.textures[1] == 0) {
            // The run's second texture is the first other texture to join it.
            run.textures[1] = q.tbp;
            any = true;
        }

        run.quads.push_back(i);
    }

    close_pair_run(run, input.effects);

    return any;
}

std::vector<EffectRenderer::QuadPair> EffectRenderer::pair_quads(
    const FrameInput& input, RenderState& state
) const {
    // A frame that cannot pair draws its quads as they are.
    if (!pairs_allowed(input, state)) {
        return {};
    }

    PairRun run;

    run.pairs.resize(input.effects.size());

    // No run had two textures: no pair runs this frame.
    if (!grow_pair_runs(input, state, run)) {
        return {};
    }

    return std::move(run.pairs);
}

void EffectRenderer::apply_colour_state(
    const gs::Tex0& tex0, float scale, std::uint64_t alpha_bits
) {
    const int tcc_val = tex0.tcc ? 1 : 0;

    // Each uniform is set only when it changed since the last draw.
    if (tcc_val != m_applied.tcc) {
        glUniform1i(m_tcc, tcc_val);
        m_applied.tcc = tcc_val;
    }

    const int tfx_val = static_cast<GLint>(tex0.tfx);

    // The texture function, set only when it changed.
    if (tfx_val != m_applied.tfx) {
        glUniform1i(m_tfx, tfx_val);
        m_applied.tfx = tfx_val;
    }

    // The texture alpha scale, set only when it changed.
    if (scale != m_applied.alpha_scale) {
        glUniform1f(m_tex_alpha_scale, scale);
        m_applied.alpha_scale = scale;
    }

    // The blend is set again only when ALPHA changed.
    if (alpha_bits != m_applied.alpha_bits) {
        const GlBlend b = translate_blend(gs::Alpha::decode(alpha_bits));

        // Only source-over blends add the medium's in-scattering. Additive/subtractive
        // effects attenuate their own radiance without injecting fog on every overdraw.
        glUniform1i(
            m_active_shader->uniform("atmosphere_inscatter"), (alpha_bits & 0xCFu) == 0x44u ? 1 : 0
        );

        // The opaque part draws with no blend.
        if (m_part == EffectPart::Opaque) {
            glDisable(GL_BLEND);
        } else {
            glEnable(GL_BLEND);
        }

        glBlendEquation(b.equation);
        glBlendFuncSeparate(b.src, b.dst, GL_ONE, GL_ZERO);
        glBlendColor(0.0f, 0.0f, 0.0f, b.constant);
        glUniform1i(m_source_scale, static_cast<GLint>(b.source_scale));
        glUniform1f(m_source_fix, b.fix);
        m_applied.alpha_bits = alpha_bits;
    }
}

float EffectRenderer::bind_native_image(
    const EffectGlState& wanted, TextureHandle image, RenderState& state
) {
    // A mipmapped material (a tiled surface seen far away) gets its chain made natively.
    if (wanted.mipmap && !state.textures.has_mipmaps(image)) {
        state.textures.ensure_mipmaps(image);
    }

    state.textures.bind_upscaled_texture_colours(
        image, *m_active_shader, m_texture_filter, wanted.repeat_s, wanted.repeat_t
    );
    const auto magnify = static_cast<GLint>(wanted.mag_filter);
    const bool chain = wanted.mipmap && state.textures.has_mipmaps(image);

    const auto minify = static_cast<GLint>(
        chain ? minify_filter(true, wanted.min_filter == GL_LINEAR) : wanted.min_filter
    );
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, magnify);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, minify);
    m_applied.texture = image;
    m_applied.offscreen = 0;

    return state.textures.alpha_scale(image) == AlphaScale::Full ? 0.5f : 1.0f;
}

void EffectRenderer::apply_native_blend(const EffectState& material, bool blend) {
    // Blended by the native coefficients, through the same translation as the 2D path's; an
    // unblended quad replaces the colour and its shader weighs nothing.
    if (blend) {
        const GlBlend b = translate_blend(material.blend);

        glEnable(GL_BLEND);
        glBlendEquation(b.equation);
        // The source alpha is written as it is, never blended (draw_state.h, Blend).
        glBlendFuncSeparate(b.src, b.dst, GL_ONE, GL_ZERO);
        glBlendColor(0.0f, 0.0f, 0.0f, b.constant);
        glUniform1i(m_source_scale, static_cast<GLint>(b.source_scale));
        glUniform1f(m_source_fix, b.fix);
    } else {
        glDisable(GL_BLEND);
        glUniform1i(m_source_scale, 0);
    }
}

bool EffectRenderer::apply_native(
    const EffectState& material, TextureHandle image, bool untextured, RenderState& state
) {
    const profiling::Zone trace("Effects native state setup");
    const EffectGlState wanted = effect_gl_state(material);
    float scale = 1.0f;

    // An untextured quad's shader samples nothing; a textured one needs its image's texture.
    if (!untextured) {
        // The pool had no image for it (the capture kept none): the quad is left out.
        if (image == 0) {
            return false;
        }

        scale = bind_native_image(wanted, image, state);
    }

    // The words the older quads are keyed by no longer describe what is bound or blended.
    m_applied.clamp_bits = ~0ull;
    m_applied.tex1_bits = ~0ull;
    m_applied.alpha_bits = ~0ull;
    glUniform1i(m_tcc, wanted.tcc);
    m_applied.tcc = wanted.tcc;
    glUniform1i(m_tfx, wanted.tfx);
    m_applied.tfx = wanted.tfx;
    glUniform1f(m_tex_alpha_scale, scale);
    m_applied.alpha_scale = scale;
    glUniform1i(m_active_shader->uniform("atmosphere_inscatter"), wanted.inscatter ? 1 : 0);
    apply_native_blend(material, wanted.blend);
    set_depth_function(wanted.depth_function);

    return true;
}

void EffectRenderer::set_depth_function(unsigned function) {
    // The same comparison as the last draws needs no GL call.
    if (function == m_depth_function) {
        return;
    }

    glDepthFunc(function);
    m_depth_function = function;
}

void EffectRenderer::release() {
    // The material frees its own objects.
    if (m_material) {
        m_material->release();
    }

    m_frame_copy.release();
    m_shader.release();
    m_depth_shader.release();
    m_quad_shader.release();
    m_untextured_shader.release();
    m_active_shader = nullptr;

    // The quad index buffer exists only on Vulkan.
    if (m_quad_indices) {
        glDeleteVertexArrays(1, &m_quad_vao);
        glDeleteBuffers(1, &m_quad_indices);
        m_quad_indices = m_quad_vao = 0;
        m_quad_capacity = 0;
    }

    // The vertex buffer, if init made it.
    if (m_vbo != 0) {
        glDeleteBuffers(1, &m_vbo);
        m_vbo = 0;
    }

    // The vertex array, if init made it.
    if (m_vao != 0) {
        glDeleteVertexArrays(1, &m_vao);
        m_vao = 0;
    }
}

}  // namespace openrac::renderer
