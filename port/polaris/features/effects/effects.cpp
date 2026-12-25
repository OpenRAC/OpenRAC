// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The effect renderer's code (effects.h): the effect quads, the strips and the liquids, drawn
// through the direct renderer's GS state. Also here: the off-screen targets the 2D path drew,
// sampled where an effect's TEX0 names them, and the haze patches that move the picture behind
// them.

#include "polaris/features/effects/effects.h"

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
#include "polaris/assets/textures/texture_pack.h"
#include "polaris/core/frame/colour_graph.h"
#include "polaris/core/frame/raster_pass.h"
#include "polaris/core/frame/surface_chain.h"
#include "polaris/core/settings/enhanced_rendering.h"
#include "polaris/core/settings/render_opt.h"
#include "polaris/features/direct/direct.h"
#include "polaris/features/direct/gs.h"
#include "polaris/features/effects/shader_sources.h"
#include "polaris/features/effects/strip_clip.h"
#include "polaris/gpu/buffer.h"
#include "polaris/gpu/device.h"
#include "polaris/gpu/draw_state.h"
#include "polaris/gpu/slots.h"
#include "polaris/gpu/submit.h"
#include "polaris/gpu/target.h"
#include "polaris/gpu/texture.h"
#include "renderer_shaders.h"

namespace openrac::renderer {

unsigned EffectRenderer::panel_texture(const EffectQuad& quad) {
    // Without sampled targets the 2D path keeps no panels to look up.
    if (!g_quads_sample_targets || quad.texture == 0) {
        return 0;
    }

    const std::uint32_t block = gs::Tex0::decode(quad.texture).tbp0;

    // The panel drawn at the place the quad samples.
    for (const OffscreenTexture& o : g_offscreen_textures) {
        // This panel was drawn there.
        if (o.block == block) {
            return o.texture;
        }
    }

    return 0;
}

std::vector<TextureHandle> EffectRenderer::image_textures(
    const FrameInput& input, RenderState& state
) {
    std::vector<TextureHandle> textures;

    textures.reserve(input.effect_images.size());

    // The pixels are the capture's own, never game memory.
    for (const UiImage& image : input.effect_images) {
        textures.push_back(
            image.image ? state.textures.ui_image(
                              image.hash, *image.image, image.indexed.get(), ImageUse::Effect
                          )
                        : 0
        );
    }

    return textures;
}

EffectRenderer::EffectTexture EffectRenderer::quad_texture(
    const EffectQuad& quad, std::span<const TextureHandle> images, RenderState& state
) {
    // Nothing is sampled, or the snapshot the pass takes later.
    if (quad.untextured || quad.frame_copy) {
        return {};
    }

    // A texture the window keeps.
    if (quad.key != 0) {
        return {.image = state.textures.placed(quad.key).value_or(0)};
    }

    TextureHandle image =
        quad.image != 0 && quad.image <= images.size() ? images[quad.image - 1] : 0;

    // No image of its own: a panel, else the picture the game loaded there.
    if (image == 0) {
        // The 2D path drew the panel this frame or the last.
        if (const unsigned panel = panel_texture(quad)) {
            return {.drawn = panel};
        }

        // The quad names no place, or the game loaded nothing there.
        if (quad.texture == 0
            || (image = state.textures.resolve(gs::Tex0::decode(quad.texture), {0, false, 0x80}))
                   == state.textures.placeholder()) {
            return {};
        }
    }

    // A pack maker's dump groups the textures that take turns: by the quad's slot when it has one,
    // else by their place in the game's texture memory.
    constexpr std::uint64_t kQuadSlot = std::uint64_t{1} << 32;  // ids apart from places

    state.textures
        .watch(quad.id != 0 ? quad.id | kQuadSlot : gs::Tex0::decode(quad.texture).tbp0, image);

    return {.image = image};
}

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

namespace {

// How far a haze patch at full strength moves the picture behind it, a part of its radius on the
// screen (Haze: the offset in pixels is the strength times the radius in pixels). The game moves
// its corners by a few hundredths of the picture; this keeps the shimmer subtle at any size.
constexpr float kFrameCopyHazeStrength = 0.12f;

// A strip that only writes the destination alpha: its blend leaves the colour as it is.
bool alpha_only_strip(const EffectStrip& strip) {
    const Blend& blend = strip.state.blend;

    return blend.enabled && !strip.frame_copy && blend.source_k == 0 && blend.source_m == 0
           && blend.dest_k == 0 && blend.dest_m == 1;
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

StripLayers strip_layers(
    const EffectStrip& mask, const EffectStrip& light, std::span<const EffectVertex> vertices
) {
    // One image of the game's under both, neither moved nor cut on its own.
    if (light.image == 0 || mask.image != light.image || mask.untextured || light.untextured
        || mask.frame_copy || light.frame_copy || mask.surface != 0 || light.surface != 0
        || mask.uv_motion.enabled || light.uv_motion.enabled || mask.cut || light.cut) {
        return StripLayers::None;
    }

    const EffectState& state = light.state;
    const Blend& blend = state.blend;

    // The light is weighed by the frame's alpha and the mask leaves the frame's colour.
    if (!blend.enabled || blend.weight != BlendWeight::DestinationAlpha || blend.source_m != 0
        || blend.dest_m != 1 || !alpha_only_strip(mask)) {
        return StripLayers::None;
    }

    const bool add = blend.source_k == 1 && blend.dest_k == 0;
    const bool boost = blend.source_k == -1 && blend.dest_k == 1;
    EffectState same = mask.state;

    same.blend = blend;

    // Both write every colour channel of each pixel and no depth, with one state but the blend.
    if ((!add && !boost) || same != state || state.depth_write
        || state.colour_writes != kWriteColour || state.combine != TextureCombine::Modulate
        || !state.texture_alpha || state.alpha_test.compare != Compare::Never
        || state.alpha_test.fail != FailWrites::Colour) {
        return StripLayers::None;
    }

    // The mask lies under the whole of the light and under nothing else.
    if (mask.count != light.count || !strip_in_range(mask, vertices)
        || !strip_in_range(light, vertices) || !same_corners(vertices, light, mask)) {
        return StripLayers::None;
    }

    return add ? StripLayers::Add : StripLayers::Boost;
}

namespace {

// Whether `blend` puts the drawn colour in the target's place, `opaque_alpha` when every pixel's
// alpha is 1.0.
bool replaces_target(const Blend& blend, bool opaque_alpha) {
    // Unblended, or weighed by nothing.
    if (!blend.enabled
        || (blend.source_k == 0 && blend.source_m == 1 && blend.dest_k == 0 && blend.dest_m == 0)) {
        return true;
    }

    const bool whole = blend.weight == BlendWeight::Constant
                           ? blend.constant == 1.0f
                           : blend.weight == BlendWeight::SourceAlpha && opaque_alpha;

    return whole && source_over(blend);
}

// Whether an alpha test is one that keeps some pixels and not others.
bool tests_pixels(const AlphaTest& test) {
    return test.compare != Compare::Always && test.compare != Compare::Never;
}

// The minifying filter of a texture with mipmaps (`chain`) or without, `linear` or nearest.
gpu::Filter minify_filter(bool chain, bool linear) {
    // With mipmaps: two levels blended, or the nearest level's nearest texel.
    if (chain) {
        return linear ? gpu::Filter::Smooth : gpu::Filter::NearestCopy;
    }

    return linear ? gpu::Filter::Linear : gpu::Filter::Nearest;
}

}  // namespace

bool opaque_effect_quad(const EffectQuad& quad) {
    const EffectState& state = quad.state;
    const bool opaque_alpha =
        !state.texture_alpha && std::ranges::all_of(quad.rgba, [](std::uint32_t colour) {
            return (colour >> 24) == 0x80;
        });
    // Every pixel passes: no test, or one an opaque pixel passes.
    const bool passes = state.alpha_test.compare == Compare::Always
                        || (opaque_alpha && state.alpha_test.compare == Compare::GreaterEqual
                            && state.alpha_test.reference <= 0x80);

    // The depth of a pixel may be written early only when its colour is written too.
    return state.depth_write && !quad.frame_copy
           && state.depth == DepthTest{true, DepthCompare::GreaterEqual} && passes
           && replaces_target(state.blend, opaque_alpha);
}

bool EffectRenderer::draws(const EffectStrip& strip) const {
    // The liquids' part draws those before the mobys, the rest's the others.
    switch (m_part) {
        case EffectPart::Opaque:
            return false;
        case EffectPart::Liquids:
            return strip.before_mobys;
        case EffectPart::Rest:
            return !strip.before_mobys;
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

    // An opaque quad goes to the opaque pass, but for one of a panel, which is drawn in between.
    if (input.opaque_effects && (m_split_opaque || m_part == EffectPart::Opaque)
        && opaque_effect_quad(quad) && (quad.key != 0 || quad.image != 0 || !panel_texture(quad))) {
        return m_part == EffectPart::Opaque;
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
    m_stream.write({}, gpu::Usage::Stream);
    make_inputs(m_inputs, 0);

    // The quads are drawn from an index buffer, with four vertices a quad, not six.
    m_quad_indices.write({}, gpu::Usage::Static);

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

void EffectRenderer::build_layer_shader() {
    m_layer_tried = true;
    std::string fragment = effect_sources::base_fragment(true);

    // With a material the strips take its plain source; one without stays with two draws.
    if (m_material) {
        const auto plain = m_material->quad_fragment_source();

        // The material moves or shades every strip itself.
        if (!plain) {
            return;
        }

        fragment = effect_sources::fragment(std::move(fragment), *plain);
    }

    constexpr std::string_view kDefine = "OPENRAC_EFFECT_LAYERS";
    std::string error;

    // Without the shader the strips are drawn one by one, their light held at the frame's alpha.
    if (!m_layer_shader.build(
            "effect layers",
            effect_sources::with_define(std::string(shaders::effect_vert), kDefine),
            effect_sources::with_define(std::move(fragment), kDefine),
            error
        )) {
        log::warn("Layered effect strips are drawn one by one: {}", error);
        m_layer_shader.release();
    }
}

std::vector<StripLayers> EffectRenderer::pair_layers(const FrameInput& input) {
    std::vector<StripLayers> layers;

    // Each strip and the one after it, both drawn by this part.
    for (std::size_t i = 0; i + 1 < input.strips.size(); ++i) {
        const EffectStrip& mask = input.strips[i];
        const EffectStrip& light = input.strips[i + 1];
        const StripLayers pair = strip_layers(mask, light, input.strip_vertices);

        // Most strips are no such pair.
        if (pair == StripLayers::None || !draws(mask) || !draws(light)) {
            continue;
        }

        // The first pair of the run builds the shader.
        if (!m_layer_tried) {
            build_layer_shader();
        }

        // No shader for them: every strip is drawn on its own.
        if (m_layer_shader.id() == 0) {
            return {};
        }

        layers.resize(input.strips.size(), StripLayers::None);
        layers[i] = pair;
    }

    return layers;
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

void EffectRenderer::make_inputs(
    gpu::VertexInputs& inputs, std::size_t first, unsigned indices
) const {
    // A material's vertex stage may take location 3 (the water's), so the pair byte, for the
    // shaders that read it, has the next one.
    static constexpr std::array kFields{
        gpu::VertexField{0, gpu::VertexFormat::Float3, offsetof(Vertex, x)},
        gpu::VertexField{1, gpu::VertexFormat::Float2, offsetof(Vertex, s)},
        gpu::VertexField{2, gpu::VertexFormat::UnitByte4, offsetof(Vertex, r)},
        gpu::VertexField{kPairLocation, gpu::VertexFormat::UnitByte1, offsetof(Vertex, pair)},
    };
    const gpu::VertexStream stream{
        .buffer = m_stream.id(),
        .layout = {kFields, sizeof(Vertex)},
        .start = first * sizeof(Vertex),
    };

    inputs.make({&stream, 1}, indices);
}

void EffectRenderer::make_layer_inputs(std::size_t mask, std::size_t light) {
    static constexpr std::array kLight{
        gpu::VertexField{0, gpu::VertexFormat::Float3, offsetof(Vertex, x)},
        gpu::VertexField{1, gpu::VertexFormat::Float2, offsetof(Vertex, s)},
        gpu::VertexField{2, gpu::VertexFormat::UnitByte4, offsetof(Vertex, r)},
    };
    static constexpr std::array kMask{
        gpu::VertexField{kMaskStLocation, gpu::VertexFormat::Float2, offsetof(Vertex, s)},
        gpu::VertexField{kMaskAlphaLocation, gpu::VertexFormat::UnitByte1, offsetof(Vertex, a)},
    };
    const std::array streams{
        gpu::VertexStream{
            .buffer = m_stream.id(),
            .layout = {kLight, sizeof(Vertex)},
            .start = light * sizeof(Vertex),
        },
        gpu::VertexStream{
            .buffer = m_stream.id(),
            .layout = {kMask, sizeof(Vertex)},
            .start = mask * sizeof(Vertex),
        },
    };

    m_layer_inputs.make(streams);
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

    m_quad_indices.write(gpu::bytes_of(indices), gpu::Usage::Static);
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
    shader.set(m_near_cut, m_quads_near_cut ? 1 : 0);
    shader.set(m_view_projection, view_projection);
    shader.set(m_view, view);
    shader.set(m_fog_enable, 0);
    shader.set(m_alpha_test, 0);
    shader.set(m_textured, &shader == &m_untextured_shader ? 0 : 1);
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
    gpu::set_target(state.target);
    m_draw_state = {.depth = gpu::Compare::GreaterEqual};
    gpu::use_inputs(m_inputs.id());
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
    const bool cut = cut_strip(strip, input);

    // A strip the game cuts takes the triangles the cut left.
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

            // A frame-copy strip's place in the game's picture becomes its place in the target.
            if (strip.frame_copy) {
                const auto [s, t] = frame_copy_st(v.s, v.t, state.target.picture_scale_x);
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
            || !draws(strip)) {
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
        strip_counts.push_back(static_cast<int>(m_vertices.size() - start));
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

    const std::span<const int> order = m_quad_indices.id() != 0
                                           ? std::span<const int>(kIndexedCorners)
                                           : std::span<const int>(kCorners);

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
    std::span<const EffectTexture> quad_textures,
    const std::vector<QuadPair>& quad_pairs,
    const std::vector<bool>& quad_visible
) {
    const Mat4 clip = multiply(input.camera.projection, input.camera.view);
    // A material that moves vertices in the shader is cut by the GPU, as the CPU cannot see the move.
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
        const bool second = !quad_pairs.empty() && quad_pairs[i].second != 0
                            && quad_textures[i].image == quad_pairs[i].second;
        const std::uint8_t pair = second ? 0xFF : 0;
        std::array<EffectVertex, 4> corners{};

        // Each corner with the ST it samples at.
        for (std::size_t k = 0; k < 4; ++k) {
            std::array<float, 2> st{q.st[k][0], q.st[k][1]};

            // A frame copy and a panel are read at places of their own.
            if (q.frame_copy) {
                st = frame_copy_st(q.st[k][0], q.st[k][1], state.target.picture_scale_x);
            } else if (quad_textures[i].drawn != 0) {
                st = offscreen_target_st(q.texture, q.st[k][0], q.st[k][1]);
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
    m_stream.write(gpu::bytes_of(m_vertices), gpu::Usage::Stream);

    // The index buffer must cover every quad before the quads are drawn indexed.
    if (quads && m_quad_indices.id() != 0) {
        reserve_quad_indices(m_quad_piece_total);
    }
}

EffectRenderer::PreparedEffects EffectRenderer::prepare_geometry(
    const FrameInput& input, RenderState& state, bool quads
) {
    m_vertices.clear();
    std::vector<int> strip_counts;
    std::vector<std::optional<EffectMesh>> material_meshes;

    append_strips(input, state, strip_counts, material_meshes);

    // The material uploads its meshes, then the core shader is bound again.
    if (m_material) {
        m_material->upload_meshes();
        m_shader.use();
    }

    const std::size_t quads_from = m_vertices.size();

    std::vector<TextureHandle> images = image_textures(input, state);
    std::vector<EffectTexture> quad_textures(quads ? input.effects.size() : 0);

    // What each quad this part draws samples.
    for (std::size_t i = 0; i < quad_textures.size(); ++i) {
        // A quad of another part is not looked up.
        if (draws(input.effects[i], input)) {
            quad_textures[i] = quad_texture(input.effects[i], images, state);
        }
    }

    std::vector<QuadPair> quad_pairs =
        quads ? pair_quads(input, state, quad_textures) : std::vector<QuadPair>{};
    std::vector<bool> quad_visible;

    // Enhanced world depth is a single-sample attachment. Only cull the translucent
    // particle part; opaque prepass coverage and sky/frame-copy effects stay on their own path.
    const bool plain_quads =
        !m_effect_vertices_deformed
        || (m_quad_shader.id() && render_opt::enabled(render_opt::Opt::EffectQuadShader)
            && (!m_test_shader.id() || m_test_plain));

    if (quads && m_part == EffectPart::Rest && renderer::enhanced_rendering_available()
        && plain_quads && state.target.depth_texture && !state.target.resolve_framebuffer
        && state.target.width > 0 && state.target.height > 0) {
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

    // The quads go in after the strips, when this part draws any.
    if (quads) {
        append_quads(input, state, quad_textures, quad_pairs, quad_visible);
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
        std::move(images),
        std::move(quad_textures),
        std::move(quad_pairs),
        std::move(quad_visible),
        {}
    };
}

void EffectRenderer::render(const FrameInput& input, RenderState& state) {
    const bool quads = draws_quads(input);

    const bool any = quads || std::ranges::any_of(input.strips, [&](const EffectStrip& strip) {
                         return draws(strip);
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

    std::vector<StripLayers> layers = pair_layers(input);

    begin_colour_pass(input, state);

    // Every strip and quad as triangles in one buffer, sent once; consecutive ones with the same
    // state are then one draw. A frame has hundreds to thousands of them (particles, glows), and
    // a draw each, with its own buffer and state, cost more than the rest of the frame on a phone.
    // The triangles keep their order, so what is blended over what does not change.
    std::optional<profiling::Zone> geometry;

    geometry.emplace("Effects geometry setup");
    PreparedEffects effects = prepare_geometry(input, state, quads);

    effects.layers = std::move(layers);

    geometry.reset();

    auto prepared = std::make_shared<const PreparedEffects>(std::move(effects));

    record_colour(input, state, prepared);
}

bool EffectRenderer::cut_strip(const EffectStrip& strip, const FrameInput& input) {
    // Only a strip the game cuts, and no frame copy, is cut here.
    if (!strip.cut || strip.frame_copy) {
        return false;
    }

    m_cut_vertices.clear();

    // Each triangle of the strip is cut at the edges of the game's view.
    for (std::uint32_t k = 0; k + 2 < strip.count; ++k) {
        const auto* at = &input.strip_vertices[strip.first + k];

        clip_strip_triangle(strip.cut_matrix, {at[0], at[1], at[2]}, m_cut_vertices);
    }

    return true;
}

void EffectRenderer::append_depth_strips(const FrameInput& input) {
    // The strips this part draws, as triangles with only a position.
    for (const EffectStrip& strip : input.strips) {
        // A strip drawn by another part is skipped.
        if (!draws(strip)) {
            continue;
        }

        // The same triangles as the colour pass: a depth the game never draws hides the rest.
        // A strip the game cuts gives the triangles the cut left.
        if (cut_strip(strip, input)) {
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
    const std::vector<TextureHandle> images = image_textures(input, state);

    // The quads this part draws, after the strips.
    for (const EffectQuad& q : input.effects) {
        // A quad drawn by another part is skipped.
        if (!draws(q, input)) {
            continue;
        }

        // The colour pass leaves out a quad whose texture is not there.
        if (!q.untextured && quad_texture(q, images, state) == EffectTexture{}) {
            continue;
        }

        // Two triangles a quad, 0 1 2 and 1 2 3.
        for (const int corner : {0, 1, 2, 1, 2, 3}) {
            const auto& v = q.corner[corner];

            m_vertices.push_back({v[0], v[1], v[2], 0, 0, 0, 0, 0, 0});
        }
    }
}

void EffectRenderer::bind_depth_pass(const FrameInput& input, const RenderState& state) {
    const Mat4 view_projection = multiply(input.camera.projection, input.camera.view);

    m_depth_shader.use();
    m_depth_shader.set("view_projection", view_projection);
    m_depth_shader.set("view", input.camera.view);
    gpu::set_draw_state(state.prepass_normals ? gpu::kOpaque : gpu::kDepthOnly);
    gpu::use_inputs(m_inputs.id());
    m_stream.write(gpu::bytes_of(m_vertices), gpu::Usage::Stream);
}

void EffectRenderer::draw_depth(const FrameInput& input, RenderState& state, int quad_start) {
    const auto draw = [&](int first, int count) {
        gpu::draw_vertices(gpu::Topology::Triangles, first, count);
        ++state.stats.draw_calls;
        state.stats.triangles += count / 3;
    };
    const RasterBuffer geometry{m_stream.id(), m_vertices.size() * sizeof(Vertex)};
    const auto reads = raster_reads("depth prepass effect inputs", {{&geometry, 1}});

    // The reads could not be ordered before the draws: the pass fails with that error.
    if (!reads) {
        throw std::runtime_error(reads.error().message);
    }

    // Depth clamp keeps quads past the far plane (the GS has none) and strips nearer than the
    // near plane; effect.vert's clip distance cuts each where it should (near_cut).
    const bool clamp = !input.depth_clamp && gpu::limits().depth_clamp;

    // Turn the depth clamp on when the frame has not and the driver has it.
    if (clamp) {
        gpu::set_depth_clamp(true);
    }

    const int near_cut = m_depth_shader.uniform("near_cut");

    // The strips, before quad_start, are drawn with the near cut off.
    if (quad_start != 0) {
        m_depth_shader.set(near_cut, 0);
        draw(0, quad_start);
    }

    // The quads, after quad_start, are drawn with the near cut on.
    if (quad_start < static_cast<int>(m_vertices.size())) {
        m_depth_shader.set(near_cut, 1);
        draw(quad_start, static_cast<int>(m_vertices.size()) - quad_start);
    }

    // Put the depth clamp back as it was.
    if (clamp) {
        gpu::set_depth_clamp(false);
    }
}

void EffectRenderer::render_depth(const FrameInput& input, RenderState& state) {
    // Only the opaque part draws a depth prepass, and only when opaque effects are on.
    if (m_part != EffectPart::Opaque || !input.opaque_effects) {
        return;
    }

    m_vertices.clear();
    append_depth_strips(input);

    const auto quad_start = static_cast<int>(m_vertices.size());

    append_depth_quads(input, state);

    // Nothing to draw into the depth buffer.
    if (m_vertices.empty()) {
        return;
    }

    bind_depth_pass(input, state);
    draw_depth(input, state, quad_start);
}

bool EffectRenderer::draws_frame_copy(const FrameInput& input) const {
    const auto strip_copy = [&](const EffectStrip& strip) {
        return strip.frame_copy && strip.count >= 3
               && static_cast<std::size_t>(strip.first) + strip.count <= input.strip_vertices.size()
               && draws(strip);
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

        // Without the copy's texture there is no frame copy.
        if (!m_frame_copy.create_colour(target.width, target.height, error)) {
            log::warn("Effect frame copy unavailable: {}", error);
            return 0;
        }
    }

    const gpu::Rect whole{.width = target.width, .height = target.height};

    const auto copied = colour_snapshot(
        target,
        m_frame_copy.id(),
        gpu::samples_of(target.framebuffer),
        [from = target.framebuffer, to = m_frame_copy.id(), whole](bool depth) {
            // Only the colour is copied; the snapshot asks for no depth.
            if (!depth) {
                gpu::copy({from, to, whole, whole});
            }
        },
        SnapshotAttachments::Colour
    );

    // Without the copy the strips that read it are left out.
    if (!copied) {
        log::warn("Effect frame copy failed: {}", copied.error().message);
        return 0;
    }

    return m_frame_copy.colour_texture();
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

bool EffectRenderer::may_pair(
    const EffectQuad& q, const EffectTexture& texture, RenderState& state
) {
    // An alpha-tested quad is drawn by m_test_shader, and an animated texture changes under a run.
    return texture.image != 0 && !tests_pixels(q.state.alpha_test)
           && !state.textures.animated(texture.image);
}

void EffectRenderer::close_pair_run(PairRun& run) {
    // A run with two textures becomes a pair run; a run of one keeps its plain draws.
    if (run.textures.second != 0) {
        // Every quad of the run gets the run's two textures.
        for (const std::size_t i : run.quads) {
            run.pairs[i] = run.textures;
        }
    }

    run.quads.clear();
    run.textures = {};
}

bool EffectRenderer::grow_pair_runs(
    const FrameInput& input,
    RenderState& state,
    std::span<const EffectTexture> textures,
    PairRun& run
) const {
    bool any = false;

    // Grow runs of quads in draw order, each with at most two textures and one state.
    for (std::size_t i = 0; i < input.effects.size(); ++i) {
        const EffectQuad& q = input.effects[i];

        // A quad this pass does not draw does not end a batch either.
        if (!draws(q, input)) {
            continue;
        }

        // A quad that cannot pair ends the run and joins none.
        if (!may_pair(q, textures[i], state)) {
            close_pair_run(run);
            continue;
        }

        const TextureHandle image = textures[i].image;
        const bool joins =
            !run.quads.empty() && input.effects[run.quads.front()].state == q.state
            && (image == run.textures.first || image == run.textures.second
                || (run.textures.second == 0 && state.textures.alpha_scale(image) == run.scale));

        // A quad that cannot join starts a new run with its texture first.
        if (!joins) {
            close_pair_run(run);
            run.textures.first = image;
            run.scale = state.textures.alpha_scale(image);
        } else if (image != run.textures.first && run.textures.second == 0) {
            // The run's second texture is the first other texture to join it.
            run.textures.second = image;
            any = true;
        }

        run.quads.push_back(i);
    }

    close_pair_run(run);

    return any;
}

std::vector<EffectRenderer::QuadPair> EffectRenderer::pair_quads(
    const FrameInput& input, RenderState& state, std::span<const EffectTexture> textures
) const {
    // A frame that cannot pair draws its quads as they are.
    if (!pairs_allowed(input, state)) {
        return {};
    }

    PairRun run;

    run.pairs.resize(input.effects.size());

    // No run had two textures: no pair runs this frame.
    if (!grow_pair_runs(input, state, textures, run)) {
        return {};
    }

    return std::move(run.pairs);
}

void EffectRenderer::set_blend(const GpuBlend& blend) {
    m_draw_state.blend = blend.mix;
    m_draw_state.blend_constant = {0.0f, 0.0f, 0.0f, blend.constant};
    m_active_shader->set(m_source_scale, static_cast<int>(blend.source_scale));
    m_active_shader->set(m_source_fix, blend.fix);
}

float EffectRenderer::bind_drawn(unsigned drawn) {
    // Bound again only when it changed since the last draw.
    if (m_applied.texture.drawn != drawn) {
        gpu::use_texture(0, drawn);
        m_active_shader->set("upscaled_texture_colours_ready", 0);
        gpu::set_wrap(drawn, gpu::Wrap::Clamp, gpu::Wrap::Clamp);
        gpu::set_filter(drawn, gpu::Filter::Linear, gpu::Filter::Linear);
    }

    return 0.5f;
}

float EffectRenderer::bind_image(
    const EffectGpuState& wanted, TextureHandle image, RenderState& state
) {
    const EffectGpuState& set = m_applied.sampling;
    // The filter and the wrap are the bound texture's own state: set for each texture bound, not
    // only when they change.
    const bool rebound = image != m_applied.texture.image || wanted.repeat_s != set.repeat_s
                         || wanted.repeat_t != set.repeat_t;
    // A mipmapped material (a tiled surface seen far away) gets its chain made natively, which
    // makes its GPU texture anew.
    const bool chain_made =
        wanted.mipmap && !state.textures.has_mipmaps(image) && state.textures.ensure_mipmaps(image);

    // A texture bound anew, or remade with a chain, takes its wrap and colours again.
    if (rebound || chain_made) {
        state.textures.bind_upscaled_texture_colours(
            image, *m_active_shader, m_texture_filter, wanted.repeat_s, wanted.repeat_t
        );
    }

    // The filter is set when the texture, its chain or the material's filter changed.
    if (rebound || chain_made || wanted.mag_filter != set.mag_filter
        || wanted.min_filter != set.min_filter || wanted.mipmap != set.mipmap) {
        const bool chain = wanted.mipmap && state.textures.has_mipmaps(image);

        gpu::set_filter(
            state.textures.gpu_texture(image),
            wanted.mag_filter,
            minify_filter(chain, wanted.min_filter == gpu::Filter::Linear)
        );
    }

    return state.textures.alpha_scale(image) == AlphaScale::Full ? 0.5f : 1.0f;
}

void EffectRenderer::apply_combine(const EffectGpuState& wanted, float scale) {
    // Each uniform is set only when it changed since the last draw.
    if (wanted.tcc != m_applied.tcc) {
        m_active_shader->set(m_tcc, wanted.tcc);
        m_applied.tcc = wanted.tcc;
    }

    // The texture function, set only when it changed.
    if (wanted.tfx != m_applied.tfx) {
        m_active_shader->set(m_tfx, wanted.tfx);
        m_applied.tfx = wanted.tfx;
    }

    // The texture alpha scale, set only when it changed.
    if (scale != m_applied.alpha_scale) {
        m_active_shader->set(m_tex_alpha_scale, scale);
        m_applied.alpha_scale = scale;
    }
}

void EffectRenderer::apply_blend(const EffectState& material, const EffectGpuState& wanted) {
    // The blend is set only when it changed.
    if (m_applied.blend == material.blend) {
        return;
    }

    // Only source-over blends add the medium's in-scattering. Additive and subtractive effects
    // attenuate their own radiance without injecting fog on every overdraw.
    m_active_shader->set("atmosphere_inscatter", wanted.inscatter ? 1 : 0);
    m_applied.blend = material.blend;

    // An unblended draw replaces the colour, and its shader weighs nothing.
    if (wanted.blend) {
        set_blend(translate_blend(material.blend));
    } else {
        m_active_shader->set(m_source_scale, 0);
    }

    // The opaque part draws with no blend.
    if (!wanted.blend || m_part == EffectPart::Opaque) {
        m_draw_state.blend = gpu::kReplace;
    }
}

bool EffectRenderer::apply(
    const EffectState& material, const EffectTexture& texture, bool untextured, RenderState& state
) {
    const profiling::Zone trace("Effects state setup");
    const EffectGpuState wanted = effect_gpu_state(material);
    float scale = 1.0f;

    // An untextured draw's shader samples nothing; a textured one needs its texture.
    if (!untextured) {
        // Nothing to sample: the draw is left out.
        if (texture == EffectTexture{}) {
            return false;
        }

        scale = texture.drawn != 0 ? bind_drawn(texture.drawn)
                                   : bind_image(wanted, texture.image, state);
        m_applied.texture = texture;
        m_applied.sampling = wanted;
    }

    apply_combine(wanted, scale);
    apply_blend(material, wanted);
    m_draw_state.depth = wanted.depth;

    return true;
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
    m_layer_shader.release();
    m_layer_tried = false;
    m_layer_inputs.release();
    m_active_shader = nullptr;

    m_quad_inputs.release();
    m_quad_indices.release();
    m_quad_capacity = 0;
    m_inputs.release();
    m_stream.release();
}

}  // namespace openrac::renderer
