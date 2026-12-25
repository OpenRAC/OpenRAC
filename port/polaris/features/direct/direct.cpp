// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The 2D layer's bucket renderer (direct.h): the blend and test words of the game as native ones,
// the GPU state of each draw, the off-screen panels and kept pictures, and where the draws go on a
// target wider than the game's picture.

#include "polaris/features/direct/direct.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <format>
#include <utility>
#include <vector>

#include "common/env.h"
#include "common/log.h"
#include "common/stats.h"
#include "polaris/features/direct/frame_snapshot.h"
#include "polaris/gpu/draw.h"
#include "polaris/gpu/target.h"
#include "renderer_shaders.h"

namespace openrac::renderer {
namespace {

// The nearest depth a world surface reaches in the window's 0 to 1 (bigger is nearer), unless it
// touches the near plane: past it lies the last 2^-16 of the range, a hair in front of that plane.
// Going Commando's Mini-Nuke flash is a whole-screen quad about 16 steps of 24-bit depth below
// the top.
constexpr double kNearestWorldDepth = 1.0 - 1.0 / 65536.0;

// A test compares against the depth buffer (GEQUAL or GREATER); ALWAYS and NEVER need none.
bool tests_depth(const DirectState& s) {
    return s.depth.enabled
           && (s.depth.compare == DepthCompare::GreaterEqual
               || s.depth.compare == DepthCompare::Greater);
}

}  // namespace

Blend blend_from_gs(const gs::Alpha& alpha) {
    auto coefficient = [&](std::uint8_t which, std::int8_t& k, std::uint8_t& m) {
        k = static_cast<std::int8_t>((alpha.a == which ? 1 : 0) - (alpha.b == which ? 1 : 0));
        m = alpha.d == which ? 1 : 0;
    };
    Blend out;

    out.enabled = true;
    coefficient(0, out.source_k, out.source_m);  // Cs
    coefficient(1, out.dest_k, out.dest_m);      // Cd
    out.weight = BlendWeight::Constant;

    // C picks the weight: the source's alpha (0), the destination's (1), else FIX.
    if (alpha.c == 0) {
        out.weight = BlendWeight::SourceAlpha;
    } else if (alpha.c == 1) {
        out.weight = BlendWeight::DestinationAlpha;
    }

    out.constant =
        out.weight == BlendWeight::Constant ? static_cast<float>(alpha.fix) / 128.0f : 0.0f;

    return out;
}

namespace {

// A blend's coefficients (source_k, source_m, dest_k, dest_m), whether it is weighed by its
// constant, and whether that constant is above 1.
struct BlendCoefficients {
    std::int8_t ks;
    int ms;
    std::int8_t kd;
    int md;
    bool by_constant;
    bool over_one;
};

// Returns the coefficients of `blend`.
BlendCoefficients blend_coefficients(const Blend& blend) {
    const bool by_constant = blend.weight == BlendWeight::Constant;

    return {
        blend.source_k,
        blend.source_m,
        blend.dest_k,
        blend.dest_m,
        by_constant,
        by_constant && blend.constant > 1.0f
    };
}

// One term of a blend on the GPU: its factor, its sign, and whether the GPU has it exactly.
struct BlendTerm {
    gpu::Factor factor;
    int sign;
    bool exact;
};

// Returns the term for a coefficient (k w + m), with `factor` and `one_minus` the factors for the
// weight w and (1 - w).
BlendTerm blend_term(std::int8_t k, int m, gpu::Factor factor, gpu::Factor one_minus) {
    // A coefficient of 0, (w), (1 - w) or (-w) maps onto one factor; anything else is
    // approximated.
    if (k == 0) {
        return {m != 0 ? gpu::Factor::One : gpu::Factor::Zero, 1, true};
    }

    // (w)
    if (k == 1 && m == 0) {
        return {factor, 1, true};
    }

    // (1 - w)
    if (k == -1 && m == 1) {
        return {one_minus, 1, true};
    }

    // (-w)
    if (k == -1 && m == 0) {
        return {factor, -1, true};
    }

    return {gpu::Factor::One, 1, false};  // w + 1: more than a factor reaches
}

// Lets the shader weigh Cs where the factors cannot: by its alpha or by a constant above 1 with Cd
// not weighed, or as (Cs - Cd) As + Cd rounded as the chip does.
void weigh_source(const Blend& blend, GpuBlend& out) {
    const auto [ks, ms, kd, md, by_constant, over_one] = blend_coefficients(blend);

    // Cs weighed by its alpha or by a constant above 1, Cd not weighed: the shader weighs Cs
    // (SourceScale).
    if ((ks == 1 || ks == -1) && ms == 0 && kd == 0
        && (blend.weight == BlendWeight::SourceAlpha || over_one)) {
        out.mix.source = gpu::Factor::One;
        out.source_scale = by_constant ? SourceScale::Fix : SourceScale::Alpha;
        out.fix = blend.constant;
    } else if (over_one && (ks != 0 || kd != 0)) {
        out.exact = false;  // a constant above 1 that weighs Cd too: the GPU's constant stops at 1
    } else if (ks == 1 && ms == 0 && kd == -1 && md == 1
               && blend.weight == BlendWeight::SourceAlpha) {
        // (Cs - Cd) As + Cd: the chip cuts the weighted part down to a whole number, the GPU rounds the
        // sum. The shader writes Cs As a hair under it (SourceScale::Over), so that rounding cuts.
        out.mix.source = gpu::Factor::One;
        out.source_scale = SourceScale::Over;
    }
}

// Sets the operation from the signs of the two terms.
void set_operation(int src_sign, int dst_sign, GpuBlend& out) {
    // The signs of the two terms pick it.
    if (src_sign > 0 && dst_sign > 0) {
        out.mix.op = gpu::BlendOp::Add;
    } else if (src_sign < 0 && dst_sign > 0) {
        out.mix.op = gpu::BlendOp::TargetMinusSource;  // dst - src
    } else if (src_sign > 0 && dst_sign < 0) {
        out.mix.op = gpu::BlendOp::SourceMinusTarget;  // src - dst
    } else {
        // Both negative: the result is never above 0, and colour clamps.
        out.mix.source = gpu::Factor::Zero;
        out.mix.target = gpu::Factor::Zero;
        out.mix.op = gpu::BlendOp::Add;
    }
}

}  // namespace

GpuBlend translate_blend(const Blend& blend) {
    const auto [ks, ms, kd, md, by_constant, over_one] = blend_coefficients(blend);

    GpuBlend out;
    auto factor = gpu::Factor::SourceAlpha;
    auto one_minus = gpu::Factor::OneMinusSourceAlpha;

    // The weight picks the factor: the source's alpha, the destination's, or the constant.
    if (blend.weight == BlendWeight::DestinationAlpha) {
        factor = gpu::Factor::TargetAlpha;
        one_minus = gpu::Factor::OneMinusTargetAlpha;
    } else if (by_constant) {
        factor = gpu::Factor::ConstantAlpha;
        one_minus = gpu::Factor::OneMinusConstantAlpha;
        out.constant = std::min(1.0f, blend.constant);
    }

    // Cd (w + 1) with w the source alpha or a constant: Cd * w as the source factor TargetColour on
    // the weight the shader writes, plus Cd.
    if (ks == 0 && ms == 0 && kd == 1 && md == 1 && blend.weight != BlendWeight::DestinationAlpha) {
        out.mix.source = gpu::Factor::TargetColour;
        out.mix.target = gpu::Factor::One;
        out.mix.op = gpu::BlendOp::Add;
        out.constant = 0.0f;
        out.source_scale = by_constant ? SourceScale::WeightFix : SourceScale::WeightAlpha;
        out.fix = blend.constant;
        out.exact = !by_constant || !over_one;
        return out;
    }

    const BlendTerm src = blend_term(ks, ms, factor, one_minus);
    const BlendTerm dst = blend_term(kd, md, factor, one_minus);

    out.mix.source = src.factor;
    out.mix.target = dst.factor;
    out.exact = src.exact && dst.exact;
    weigh_source(blend, out);
    set_operation(src.sign, dst.sign, out);

    return out;
}

namespace {

// Returns the comparison of a draw whose depth test may pass a pixel. The draws of NEVER are left
// out before (DirectRenderer::draw).
gpu::Compare depth_compare(DepthCompare test) {
    // Greater than, or as near.
    switch (test) {
        case DepthCompare::GreaterEqual:
            return gpu::Compare::GreaterEqual;
        case DepthCompare::Greater:
            return gpu::Compare::Greater;
        case DepthCompare::Never:
        case DepthCompare::Always:
            break;
    }

    return gpu::Compare::Always;
}

// The shader's inputs in a DirectVertex.
constexpr std::array kFields{
    gpu::VertexField{0, gpu::VertexFormat::Float3, offsetof(DirectVertex, x)},
    gpu::VertexField{1, gpu::VertexFormat::Float3, offsetof(DirectVertex, s)},
    gpu::VertexField{2, gpu::VertexFormat::UnitByte4, offsetof(DirectVertex, rgba)},
};

constexpr gpu::VertexLayout kLayout{kFields, sizeof(DirectVertex)};

}  // namespace

DirectRenderer::DirectRenderer(std::string name, Bucket bucket, DirectConfig config)
    : BucketRenderer(std::move(name), bucket),
      m_config(config) {}

DirectRenderer::~DirectRenderer() = default;

bool DirectRenderer::init(RenderState& state, std::string& error) {
    m_painter = std::make_unique<UiPainter>(state.textures, m_config);
    std::string masked(shaders::direct_frag);

    masked.insert(masked.find('\n') + 1, "#define OPENRAC_SAMPLE_MASK 1\n");

    // Both programs must build: one plain, one that writes the sample mask.
    if (!m_program
             .build({"direct", shaders::direct_vert, shaders::direct_frag, kDrawConstants}, error)
        || !m_program_masked
                .build({"direct masked", shaders::direct_vert, masked, kDrawConstants}, error)) {
        return false;
    }

    return true;
}

void DirectRenderer::release() {
    m_program.release();
    m_program_masked.release();
    m_vertices.release();
    release_offscreen();

    // Free every kept picture.
    for (auto& [id, picture] : m_pictures) {
        (void)id;
        picture.release();
    }

    m_pictures.clear();
    m_snapshot_retry = {};
    m_screen_effects.release();
}

void DirectRenderer::keep_images(
    const FrameRecording& recording, std::span<const FrameSplice> splices
) {
    m_painter->keep_images(recording, splices);
}

void DirectRenderer::set_frame(const FrameInput& input, bool over_world) {
    m_frame = &input;
    m_painter->set_screen_mobys(static_cast<bool>(input.screen_mobys));
    m_painter->set_over_world(over_world);
    m_painter->set_over_last_picture(input.over_last_picture);
}

void DirectRenderer::render_background(const FrameInput& input, RenderState& state) {
    fit_offscreen(state.target.height);
    set_frame(input, false);
    m_painter->set_picture(state.target.picture_scale_x, state.target.wide_2d);
    m_painter->begin_frame();
    m_painter->run(*input.recording, input.splices.first(input.splices_before_world));
    flush(state, true);
    m_world_split = true;
}

void DirectRenderer::prepare(const FrameInput& input, RenderState& state) {
    const bool world_split = std::exchange(m_world_split, false);

    const std::span<const FrameSplice> after_world =
        input.splices.subspan(std::min(input.splices_before_world, input.splices.size()));

    m_prepared = true;

    // A panel left open before the world goes on after it; a whole frame starts with none.
    if (!world_split) {
        m_painter->begin_frame();
    }

    // Draws the part before the world held back (flush) are drawn even when nothing follows.
    m_nothing = m_painter->draws().empty() && after_world.empty();

    // Nothing to draw this frame.
    if (m_nothing || input.recording == nullptr) {
        return;
    }

    fit_offscreen(state.target.height);
    set_frame(input, world_split && input.level_drawn);
    m_painter->set_picture(state.target.picture_scale_x, state.target.wide_2d);
    const stats::Scope decode("2d decode");

    m_painter->set_view_pictures(input.view_pictures);
    m_painter->run(*input.recording, after_world);
}

bool DirectRenderer::draws_nothing() const {
    // Only off-screen panels drawn (or nothing at all), none of them from the frame.
    return m_prepared
           && (m_nothing
               || std::none_of(
                   m_painter->draws().begin(), m_painter->draws().end(), [](const DirectDraw& d) {
                       return d.draws() && d.state.target == 0;
                   }
               ));
}

bool DirectRenderer::nearer_than_world(const DirectDraw& d) const {
    const std::vector<DirectVertex>& vertices = m_painter->vertices();

    // Clamped world depth puts a surface in front of the near plane at the nearest depth, and a
    // draw without vertices of its own has no depth to compare.
    if (m_frame == nullptr || m_frame->depth_clamp || d.count == 0
        || std::size_t{d.first} + d.count > vertices.size()) {
        return false;
    }

    const auto first = vertices.begin() + static_cast<std::ptrdiff_t>(d.first);

    return std::all_of(
        first, first + static_cast<std::ptrdiff_t>(d.count), [](const DirectVertex& v) {
            return (static_cast<double>(v.z) + 1.0) * 0.5 >= kNearestWorldDepth;
        }
    );
}

bool DirectRenderer::reads_frame_depth() const {
    // Until a draw changes the frame's depth, it holds only the world's.
    bool world_depth = true;

    // Walk the draws in order, following what the frame's depth holds.
    for (const DirectDraw& d : m_painter->draws()) {
        // Draws into a panel neither read nor change the frame's depth.
        if (d.state.target != 0) {
            continue;
        }

        // Mobys drawn on the frame test against it, and an effect weighed by distance does too.
        if (d.mobys != 0 || d.screen.reads_depth()) {
            return true;
        }

        // A test that passes wherever the world drew needs none of the world's depth.
        if (tests_depth(d.state) && !(world_depth && nearer_than_world(d))) {
            return true;
        }

        // A depth write: later tests read that instead of the world.
        if (d.state.depth.enabled && d.state.depth_write) {
            world_depth = false;
        }
    }

    return false;
}

void DirectRenderer::render(const FrameInput& input, RenderState& state) {
    // A renderer not prepared this frame prepares itself now.
    if (!std::exchange(m_prepared, false)) {
        prepare(input, state);
        m_prepared = false;
    }

    // Nothing to draw this frame.
    if (m_nothing) {
        return;
    }

    const stats::Scope draws("2d draws");

    flush(state);
    publish_offscreen();
}

void DirectRenderer::release_offscreen() {
    // Free every off-screen target.
    for (auto& [id, target] : m_offscreen_targets) {
        (void)id;
        target->release();
    }

    m_offscreen_targets.clear();
    g_offscreen_textures.clear();
}

void DirectRenderer::fit_offscreen(int frame_height) {
    // The game's frame is 448 rows high (PAL; NTSC's 416 rounds the same way at these sizes).
    constexpr int kGameRows = 448;

    const int scale =
        std::clamp((frame_height + kGameRows - 1) / kGameRows, kOffscreenScale, kOffscreenMaxScale);
    const int side = kOffscreenPixels * scale;

    // A new side makes every target again at the next use.
    if (side != m_offscreen_side) {
        release_offscreen();
        m_offscreen_side = side;
    }
}

const FrameBuffer& DirectRenderer::offscreen(std::uint32_t id) {
    // A target made already is used again.
    for (const auto& [made, target] : m_offscreen_targets) {
        // This panel's target.
        if (made == id) {
            return *target;
        }
    }

    const int size = m_offscreen_side;
    auto target = std::make_unique<FrameBuffer>();
    std::string error;

    // A panel there is no memory for is left out of the picture.
    if (target->create_colour(size, size, error, true)) {
        gpu::clear({target->id(), size, size}, {}, 0.0f);
    } else {
        log::error("2d: no off-screen panel: {}", error);
    }

    return *m_offscreen_targets.emplace_back(id, std::move(target)).second;
}

namespace {

// Whether `s` samples a texture of the pool, not a target or a kept picture
// (DirectRenderer::sampled_texture).
bool from_pool(const DirectState& s) {
    return s.texture != 0 && !s.snapshot && s.view_picture == 0 && s.snapshot_picture == 0
           && s.source == 0;
}

// Returns how a draw of state `s` reads its texture; `mip_levels`: from smaller copies too.
gpu::Sampler sampler_of(const DirectState& s, bool mip_levels) {
    const auto reduced = mip_levels ? gpu::Filter::Smooth : gpu::Filter::Linear;

    return {
        .enlarged = s.linear_mag ? gpu::Filter::Linear : gpu::Filter::Nearest,
        .reduced = s.linear_min ? reduced : gpu::Filter::Nearest,
        .across = s.clamp_s ? gpu::Wrap::Clamp : gpu::Wrap::Repeat,
        .down = s.clamp_t ? gpu::Wrap::Clamp : gpu::Wrap::Repeat,
    };
}

}  // namespace

DirectRenderer::Queued DirectRenderer::prepare_draw(const DirectState& s, RenderState& state) {
    const RenderTarget target = draw_target(s.target, state);
    Queued queued;
    DrawConstants& constants = queued.constants;

    constants.pixel_offset =
        {0.5f / static_cast<float>(std::max(target.width, 1)),
         -0.5f / static_cast<float>(std::max(target.height, 1))};
    constants.textured = s.textured ? 1 : 0;
    constants.alpha_ref = static_cast<float>(s.alpha_test.reference);

    // Off-screen targets have one sample a pixel; the frame has several when it has a resolve
    // target. Apple's drivers for AMD GPUs ignore gl_SampleMask, so there a pixel is discarded.
#if defined(__APPLE__)
    const bool masked = false;
#else
    const bool masked = target.resolve_framebuffer != 0;
#endif
    queued.draw.program = masked ? &m_program_masked : &m_program;
    queued.draw.geometry = {.layout = &kLayout, .vertices = &m_vertices};
    queued.draw.scissor = scissor_of(s, target);

    // What a draw does not read holds the placeholder.
    queued.textures.fill(state.textures.gpu_texture(state.textures.placeholder()));

    // A textured draw reads one or two textures.
    if (s.textured) {
        read_textures(s, state, queued);
    }

    set_blend(s.blend, queued);

    return queued;
}

void DirectRenderer::read_textures(const DirectState& s, RenderState& state, Queued& queued) {
    DrawConstants& constants = queued.constants;

    queued.textures[0] = sampled_texture(s, state);
    const bool filtered = s.linear_min && from_pool(s);

    queued.samplers[0] = sampler_of(s, filtered && state.textures.has_mipmaps(s.texture));
    constants.tcc = s.tcc ? 1 : 0;
    constants.tfx = static_cast<int>(s.combine);
    constants.tex_alpha_scale = s.texture_full_alpha ? 0.5f : 1.0f;
    constants.distance_field = s.distance_field ? 1 : 0;
    constants.sharp_scale = s.sharp_scale ? 1 : 0;
    // A pack's picture drawn smaller than it is is averaged over each screen pixel (direct.frag's
    // area_filter), so it stays sharp and its lines whole.
    constants.area_filter = filtered ? state.textures.replaced_levels(s.texture) : 0;
    // Only a blended draw hides the texels its alpha clears; any other shows their colour.
    constants.area_by_alpha = s.tcc && s.blend.enabled ? 1 : 0;
    constants.sharpen_alpha = s.sharpen_alpha;

    // A glyph's distance field is read smoothly and clamped, as a sampler is by default.
    if (s.distance_field) {
        queued.textures[1] = state.textures.gpu_texture(s.field);
    }
}

unsigned DirectRenderer::sampled_texture(const DirectState& s, RenderState& render_state) {
    // The texture comes from the snapshot, a view picture, a kept picture, a target or the pool.
    if (s.snapshot) {
        return g_frame_snapshot.texture;
    }

    // A view's picture.
    if (s.view_picture != 0) {
        return s.view_picture;
    }

    // A kept picture.
    if (s.snapshot_picture != 0) {
        return picture_texture(s.snapshot_picture, render_state);
    }

    // A target.
    if (s.source != 0) {
        // A panel the game drew off-screen.
        return offscreen(s.source).colour_texture();
    }

    return render_state.textures.gpu_texture(s.texture);
}

unsigned DirectRenderer::picture_texture(std::uint32_t id, const RenderState& render_state) const {
    const auto found = m_pictures.find(id);

    // A picture kept by its id; one there was no memory for has no texture.
    if (found != m_pictures.end()) {
        return found->second.id();
    }

    // The world a menu read back as it opened (openrac_frame_snapshot_world) is the frame
    // snapshot, which the window keeps following the world drawn under the menu.
    // It has no texture either when there was no memory for it.
    if (g_frame_snapshot.picture == id) {
        return g_frame_snapshot.texture;
    }

    return render_state.textures.gpu_texture(render_state.textures.placeholder());
}

void DirectRenderer::set_blend(const Blend& blend, Queued& queued) {
    // An opaque draw replaces the target's colour.
    if (!blend.enabled) {
        return;
    }

    const GpuBlend b = translate_blend(blend);

    // Logged at debug level, as an approximation.
    if (!b.exact) {
        log::debug(
            "blend ({} w + {}) Cs + ({} w + {}) Cd, weight {} {}, approximated",
            blend.source_k,
            blend.source_m,
            blend.dest_k,
            blend.dest_m,
            static_cast<int>(blend.weight),
            blend.constant
        );
    }

    queued.draw.blend = b.mix;
    queued.draw.blend_constant = b.constant;
    queued.constants.source_scale = static_cast<int>(b.source_scale);
    queued.constants.source_fix = b.fix;
}

gpu::Rect DirectRenderer::scissor_of(const DirectState& s, const RenderTarget& target) const {
    // The scissor, from the chip's pixels to the target's: the picture's 512 x 448 onto the frame,
    // or an off-screen target's square onto its texture.
    const float sx = static_cast<float>(target.width)
                     / static_cast<float>(s.target != 0 ? kOffscreenPixels : m_config.screen_width);
    const float sy =
        static_cast<float>(target.height)
        / static_cast<float>(s.target != 0 ? kOffscreenPixels : m_config.screen_height);
    auto x0 = static_cast<int>(std::floor(static_cast<float>(s.scissor.x0) * sx));
    auto x1 = static_cast<int>(std::ceil(static_cast<float>(s.scissor.x1 + 1) * sx));
    // On a target wider than the picture, the picture's scissor goes with the picture, to the
    // target's middle (flush() says which triangles are the whole target's instead).
    const float k = target.picture_scale_x;

    // On a wide target, the picture's scissor is moved into the target's middle.
    if (s.target == 0 && k < 1.0f && !m_whole_target) {
        const float middle = 0.5f * static_cast<float>(target.width);

        x0 = static_cast<int>(
            std::floor(middle + (static_cast<float>(s.scissor.x0) * sx - middle) * k)
        );
        x1 = static_cast<int>(
            std::ceil(middle + (static_cast<float>(s.scissor.x1 + 1) * sx - middle) * k)
        );

        // The draw is cut at the screen's own sides, not at a panel's narrower scissor.
        const bool screen_wide =
            s.scissor.x0 <= 0
            && s.scissor.x1 + 1 >= static_cast<std::uint32_t>(m_config.screen_width);

        // The HUD at the target's sides (RenderTarget::wide_2d): the television's whole width is
        // the target's whole width.
        if (target.wide_2d && !s.picture && screen_wide) {
            x0 = 0;
            x1 = target.width;
        }

        // Unclipped (FrameOp::Unclipped): in its place in the middle, but out to the target's sides,
        // where the television's edge would have cut it (a glow larger than the screen).
        if (s.unclipped && screen_wide) {
            x0 = 0;
            x1 = target.width;
        }
    }

    // To the nearest line, so that two scissors that meet do not both draw the line between them.
    const auto y0 = static_cast<int>(std::lround(static_cast<float>(s.scissor.y0) * sy));
    const auto y1 = static_cast<int>(std::lround(static_cast<float>(s.scissor.y1 + 1) * sy));

    return {x0, target.height - y1, std::max(0, x1 - x0), std::max(0, y1 - y0)};
}

void DirectRenderer::keep_snapshot(std::uint32_t id, const RenderTarget& target) {
    gpu::Texture& picture = m_pictures[id];
    const bool made_before = picture.id() != 0;
    const auto now = gpu::AllocationRetry::Clock::now();

    // After a refusal the pictures are left out for a while: each try can hold the frame up.
    if (!made_before && !m_snapshot_retry.due(now)) {
        return;
    }

    // The draws of a picture without a texture are left out (draw_triangles).
    if (picture.copy_from({readable(target), target.width, target.height})) {
        // A picture that had its memory already says nothing about how much is left.
        if (!made_before) {
            m_snapshot_retry.made();
        }
    } else if (m_snapshot_retry.refused(now)) {
        log::warn(
            "2d: no memory for a {}x{} copy of the frame, left out", target.width, target.height
        );
    }
}

namespace {

// Runs a draw's alpha test as draws through `call` (alpha test, keep failing, colour, alpha
// and depth writes): one draw without a test, the fail mode's writes alone under NEVER, else the
// passing pixels and then, if they write anything, the failing ones (OpenGOAL's double draw).
template <typename Call>
void alpha_passes(const AlphaTest& test, const Call& call) {
    const bool testing = test.compare != Compare::Always;

    // Without an alpha test, one draw writes everything.
    if (!testing) {
        call(0, false, true, true, true);
        return;
    }

    // What a pixel that fails still writes: colour, depth, alpha.
    bool fail_colour = false;
    bool fail_alpha = false;
    bool fail_depth = false;

    // AFAIL picks what a failing pixel still writes.
    switch (test.fail) {
        case FailWrites::Nothing:
            break;
        case FailWrites::Colour:
            fail_colour = true;
            fail_alpha = true;
            break;
        case FailWrites::Depth:
            fail_depth = true;
            break;
        case FailWrites::Rgb:
            fail_colour = true;
            break;
    }

    // NEVER fails every pixel: only the fail mode's writes are drawn.
    if (test.compare == Compare::Never) {
        // Every pixel fails: one draw with the fail mode's writes (the
        // game's quads use NEVER with FB_ONLY for colour without depth).
        if (test.fail != FailWrites::Nothing) {
            call(0, false, fail_colour, fail_alpha, fail_depth);
        }

        return;
    }

    // OpenGOAL's double draw: the passing pixels with every write, then, if
    // failing ones still write something, those with only that.
    call(static_cast<int>(test.compare), false, true, true, true);

    // A fail mode that writes something takes a second pass for the failing pixels.
    if (test.fail != FailWrites::Nothing) {
        call(static_cast<int>(test.compare), true, fail_colour, fail_alpha, fail_depth);
    }
}

}  // namespace

void DirectRenderer::draw(const DirectDraw& d, RenderState& render_state) {
    const DirectState& s = d.state;

    // A screen effect draws over the target as drawn so far.
    if (d.screen.kind != ScreenEffectKind::None) {
        draw_screen_effect(d, render_state);
        return;
    }

    // A snapshot keeps the target as drawn so far.
    if (d.snapshot != 0) {
        // The target as drawn so far, kept as the recorder's picture.
        draw_queued();
        keep_snapshot(d.snapshot, draw_target(d.state.target, render_state));
        return;
    }

    // A moby draw hands its mobys to the frontend.
    if (d.mobys != 0) {
        draw_mobys(d, render_state);
        return;
    }

    // The direct renderer has no stencil work, so a depth test of NEVER has no output.
    if (s.depth.enabled && s.depth.compare == DepthCompare::Never) {
        return;
    }

    draw_triangles(d, render_state);
}

RenderTarget DirectRenderer::draw_target(std::uint32_t target, const RenderState& render_state) {
    // An off-screen target is its own square; else the frame.
    if (target != 0) {
        return {offscreen(target).id(), m_offscreen_side, m_offscreen_side};
    }

    return render_state.target;
}

void DirectRenderer::draw_screen_effect(const DirectDraw& d, RenderState& render_state) {
    // A screen effect works on the target as drawn so far.
    const RenderTarget target = draw_target(d.state.target, render_state);

    draw_queued();
    m_screen_effects.apply(d.screen, target, readable(target));
}

void DirectRenderer::draw_mobys(const DirectDraw& d, const RenderState& render_state) {
    const DirectState& s = d.state;

    // Mobys on the frame write its depth.
    if (s.target == 0) {
        m_world_depth = false;
    }

    draw_queued();

    // Mobys the game drew into this target: the frontend draws them.
    if (m_frame != nullptr && m_frame->target_mobys && s.target != 0) {
        const RenderTarget target = draw_target(s.target, render_state);

        gpu::set_target(target);
        m_frame->target_mobys(
            d.mobys, target.framebuffer, target.width, d.centre_x, d.centre_y, d.clear_depth
        );
    } else if (m_frame != nullptr && m_frame->screen_mobys && s.target == 0) {
        // A menu's mobys on the screen, over the world drawn under it.
        gpu::set_target(render_state.target);
        m_frame->screen_mobys(d.mobys, render_state.target, d.clear_depth);
    }
}

void DirectRenderer::draw_triangles(const DirectDraw& d, RenderState& render_state) {
    const DirectState& s = d.state;
    const RenderTarget target = draw_target(s.target, render_state);
    const Queued prepared = prepare_draw(s, render_state);

    // A picture there was no memory for has no texture, and leaves nothing to draw with.
    if (s.textured && prepared.textures[0] == 0) {
        return;
    }

    const bool depth = s.depth_write && !m_background;

    // A test after the world, before any draw changed its depth, by a draw nearer than all of it
    // passes everywhere: drawn without it (Going Commando's Mini-Nuke flash), the world's depth
    // need not be kept for the HUD.
    const bool compare_depth =
        tests_depth(s)
        && !(m_world_depth && !m_background && s.target == 0 && nearer_than_world(d));

    auto call = [&](int test, bool keep_failing, bool colour, bool write_alpha, bool write_depth) {
        Queued queued = prepared;

        queued.constants.alpha_test = test;
        queued.constants.alpha_keep_failing = keep_failing ? 1 : 0;
        queued.draw.channels = static_cast<std::uint8_t>(
            s.colour_writes
            & ((colour ? gpu::kRed | gpu::kGreen | gpu::kBlue : 0)
               | (write_alpha ? gpu::kAlpha : 0))
        );
        queued.draw.depth = compare_depth ? depth_compare(s.depth.compare) : gpu::Compare::Always;
        queued.draw.depth_write = s.depth.enabled && depth && write_depth;
        queued.draw.first = d.first;
        queued.draw.count = d.count;

        // Later tests read this draw's depth, not the world's.
        if (queued.draw.depth_write && s.target == 0) {
            m_world_depth = false;
        }

        queue(target, queued);
        ++render_state.stats.draw_calls;
        render_state.stats.triangles += d.count / 3;
    };
    alpha_passes(s.alpha_test, call);
}

void DirectRenderer::queue(const RenderTarget& target, const Queued& queued) {
    // A pass has one target, and keeps to the depth work of its draws: a draw that needs none must
    // not make a phone's GPU load the world's depth.
    const auto depth_work = [](const Queued& q) {
        return std::pair(q.draw.depth != gpu::Compare::Always, q.draw.depth_write);
    };

    // Draws that go to the same place share a pass.
    if (!m_queue.empty()
        && (m_queue_target.framebuffer != target.framebuffer
            || depth_work(m_queue.back()) != depth_work(queued))) {
        draw_queued();
    }

    m_queue_target = target;
    m_queue.push_back(queued);
}

void DirectRenderer::draw_queued() {
    std::vector<gpu::Draw> draws;

    draws.reserve(m_queue.size());

    // The queue stays where it is from here on, so the draws can point into it.
    for (const Queued& queued : m_queue) {
        gpu::Draw& draw = draws.emplace_back(queued.draw);

        draw.constants = gpu::constants_of(queued.constants);
        draw.textures = queued.textures;
        draw.samplers = queued.samplers;
    }

    gpu::draw_pass({.name = "game interface", .target = m_queue_target}, draws);
    m_queue.clear();
}

void DirectRenderer::publish_offscreen() {
    g_offscreen_textures.clear();

    // The world's quads sample each panel by its place in the game's texture memory.
    for (const UiPainter::Panel& panel : m_painter->take_sampled_panels()) {
        g_offscreen_textures.push_back({panel.block, offscreen(panel.id).colour_texture()});
    }
}

namespace {

// Returns the targets drawn into that no draw of `draws` samples: those held back to the part
// after the world (flush).
std::vector<std::uint32_t> held_targets(std::span<const DirectDraw> draws) {
    std::vector<std::uint32_t> hold_targets;

    // Collect every target drawn into.
    for (const DirectDraw& d : draws) {
        // Each target once.
        if (d.state.target != 0
            && std::find(hold_targets.begin(), hold_targets.end(), d.state.target)
                   == hold_targets.end()) {
            hold_targets.push_back(d.state.target);
        }
    }

    std::erase_if(hold_targets, [&](std::uint32_t panel) {
        return std::any_of(draws.begin(), draws.end(), [&](const DirectDraw& d) {
            return d.state.source == panel;
        });
    });

    return hold_targets;
}

// Returns whether `d` draws into one of the held targets `hold_targets`.
bool is_held(const DirectDraw& d, const std::vector<std::uint32_t>& hold_targets) {
    return d.state.target != 0
           && std::find(hold_targets.begin(), hold_targets.end(), d.state.target)
                  != hold_targets.end();
}

// Moves the corners of the triangle at `v` on the top edge of `target` (and with `sides` on its
// left edge) out by the shader's pixel_offset, if the triangle is of one colour and depth.
void to_edges(DirectVertex* v, bool sides, const RenderTarget& target) {
    // A plain fill out to the picture's top or left edge (a cutscene bar, a fade) reaches the
    // target's edge itself. The shader's pixel_offset moves every vertex a quarter of a pixel right
    // and down, which leaves the top row and left column a quarter uncovered: no pixel's centre
    // is there, but with multisampling a sample is, and that row would show the world through
    // the bar. Such a vertex is put back on the edge (the offset undone); every other is as it was.
    // Only in a triangle of one colour and depth, so that nothing interpolated across it changes
    // (a gradient's shades stay where they were). `sides`: the target's left edge is the
    // picture's (not a picture narrower than the target).
    const float edge_x = 0.5f / static_cast<float>(std::max(target.width, 1));
    const float edge_y = 0.5f / static_cast<float>(std::max(target.height, 1));
    constexpr float kOn = 1.0f - 1.0f / 65536.0f;

    // Only a triangle of one colour and depth moves.
    for (int j = 1; j < 3; ++j) {
        // Any corner that differs leaves the triangle as it is.
        if (std::memcmp(v[j].rgba, v[0].rgba, 4) != 0 || v[j].z != v[0].z) {
            return;
        }
    }

    // Move the corners on the top or left edge out by the offset.
    for (int j = 0; j < 3; ++j) {
        // A corner on the top edge moves out by half a pixel.
        if (v[j].y >= kOn) {
            v[j].y = 1.0f + edge_y;
        }

        // With `sides`, a corner on the left edge moves out too.
        if (sides && v[j].x <= -kOn) {
            v[j].x = -1.0f - edge_x;
        }
    }
}

// Returns the least and greatest of the triangle at `t`'s X (`y` false) or Y (`y` true).
std::pair<float, float> triangle_span(const DirectVertex* t, bool y) {
    // Y across the target's height.
    if (y) {
        return std::minmax({t[0].y, t[1].y, t[2].y});
    }

    return std::minmax({t[0].x, t[1].x, t[2].x});
}

// Returns whether the triangle at `t` of a draw of state `s` is its part of the whole target,
// not of the picture in its middle.
bool whole_triangle(const DirectState& s, const DirectVertex* t) {
    const auto [lo, hi] = triangle_span(t, false);
    // The frame read back is the whole screen. So is a plain fill of the screen's whole width, or of its whole height (the game clears
    // its frame in strips 32 pixels wide): its part of the whole target.
    const auto [lo_y, hi_y] = triangle_span(t, true);

    return s.snapshot || s.whole
           || (!s.textured
               && ((lo <= -0.995f && hi >= 0.995f) || (lo_y <= -0.995f && hi_y >= 0.995f)));
}

// Returns whether the triangle at `t` of a draw of state `s` is a plain fill inside the band along
// a side of the picture, which is left out.
bool on_picture_side(const DirectState& s, const DirectVertex* t) {
    const auto [lo, hi] = triangle_span(t, false);
    // What lies along one side of the picture (the black line the game draws down the
    // screen's first column) was at the television's edge; in the middle of a wider
    // target it would be a line through the world, and it is left out.
    // Only what lies inside that band: with the HUD at the target's sides, plain
    // rectangles the game moved past the edge (the Suck Cannon's gauge) are drawn.
    constexpr float kEdge = 1.0f - 3.0f / 512.0f;
    constexpr float kOut = 1.0f + 1.0f / 512.0f;

    return !s.textured && ((lo >= -kOut && hi <= -kEdge) || (lo >= kEdge && hi <= kOut));
}

}  // namespace

void DirectRenderer::flush(RenderState& state, bool background) {
    m_background = background;
    m_world_depth = true;
    const auto& vertices = m_painter->vertices();

    const bool snapshots =
        std::any_of(m_painter->draws().begin(), m_painter->draws().end(), [](const DirectDraw& d) {
            return d.snapshot != 0 || d.screen.kind != ScreenEffectKind::None;
        });

    // Nothing to draw and no snapshot to keep: the list is cleared and the flush ends.
    if (vertices.empty() && !snapshots) {
        m_painter->clear();
        return;
    }

    // Off-screen draws held back from the part before the world to the part after it (Going
    // Commando, g_quads_sample_targets). The cockpit screen's panel is cleared in
    // the 2D list before the world's place and Fizzwidget is drawn into it after: drawn where they
    // come, the clear would wipe the picture before the world's quad of that block samples it, and
    // the screen would be black. Held back, the buffer keeps the last frame's picture, as the quad
    // expects. A buffer something before the world samples is drawn where it comes.
    std::vector<std::uint32_t> hold_targets;

    // Before the world, with quads that sample targets, each target drawn into is held back.
    if (background && g_quads_sample_targets) {
        hold_targets = held_targets(m_painter->draws());
    }

    const auto held = [&](const DirectDraw& d) {
        return is_held(d, hold_targets);
    };
    const float k = state.target.picture_scale_x;
    const std::vector<DrawRun> runs = upload_vertices(hold_targets, state.target);

    // On a wide target the runs are drawn; else the draws as they are.
    if (k < 1.0f) {
        draw_runs(runs, state);
    } else {
        // Draw each draw that draws anything and is not held.
        for (const DirectDraw& d : m_painter->draws()) {
            // A held draw waits for the part after the world.
            if (d.draws() && !held(d)) {
                draw(d, state);
            }
        }
    }

    draw_queued();
    gpu::set_target(state.target);
    carry_held(hold_targets);
}

std::vector<DirectRenderer::DrawRun> DirectRenderer::upload_vertices(
    const std::vector<std::uint32_t>& hold_targets, const RenderTarget& target
) {
    std::vector<DirectVertex> placed = m_painter->vertices();

    std::vector<DrawRun> runs = place_vertices(m_painter->draws(), hold_targets, placed, target);

    m_vertices.write(std::as_bytes(std::span(placed)), gpu::Usage::Stream);

    return runs;
}

std::vector<DirectRenderer::DrawRun> DirectRenderer::place_vertices(
    std::span<const DirectDraw> draws,
    const std::vector<std::uint32_t>& hold_targets,
    std::vector<DirectVertex>& placed,
    const RenderTarget& target
) {
    // On a target wider than the game's picture: each draw as runs of triangles that are the
    // picture's (in the target's middle) or the whole target's, in the order they came.
    std::vector<DrawRun> runs;

    // On a wide target the picture's triangles are placed in its middle; the whole target's stay.
    if (target.picture_scale_x < 1.0f) {
        // The picture goes to the target's middle, at its own shape, and is cut at its own sides
        // as the television's edge cut it (scissor_of). A triangle is moved whole, so
        // nothing is stretched, except what covered the whole screen: a plain fill that spans the
        // picture's whole width (a fade, a clear, a letterbox bar) and the frame itself drawn
        // again. Those are the whole target's. A texture of the pool across the whole width (a
        // loading picture's band) keeps its shape in the middle; what is drawn under FrameOp::Wide (a
        // still picture's backdrop) is the whole target's.
        // Sort every triangle into runs, each of the picture or of the whole target.
        for (const DirectDraw& d : draws) {
            // A held draw waits for the part after the world.
            if (is_held(d, hold_targets)) {
                continue;
            }

            place_wide_draw(d, placed, target, runs);
        }

        return runs;
    }

    // On a picture as wide as the target, only the plain fills move out to the edges.
    for (const DirectDraw& d : draws) {
        // Off-screen and textured draws stay as they are.
        if (d.state.target != 0 || d.state.textured) {
            continue;
        }

        // Each triangle of the fill.
        for (std::uint32_t i = d.first; i + 3 <= d.first + d.count && i + 3 <= placed.size();
             i += 3) {
            to_edges(&placed[i], true, target);
        }
    }

    return runs;
}

void DirectRenderer::place_wide_draw(
    const DirectDraw& d,
    std::vector<DirectVertex>& placed,
    const RenderTarget& target,
    std::vector<DrawRun>& runs
) {
    const DirectState& s = d.state;

    // An off-screen draw, or one with no vertices, goes as it is.
    if (s.target != 0 || d.count == 0) {
        // Only a draw that draws anything is run.
        if (d.draws()) {
            runs.push_back({&d, d.first, d.count, true});  // an off-screen panel's own square
        }

        return;
    }

    // Look at each triangle of the draw.
    for (std::uint32_t i = d.first; i + 3 <= d.first + d.count && i + 3 <= placed.size(); i += 3) {
        const bool whole = whole_triangle(s, &placed[i]);

        // A plain fill inside the band along a side of the picture is left out.
        if (on_picture_side(s, &placed[i])) {
            continue;
        }

        // A triangle of the same draw and kind joins the last run.
        if (!runs.empty() && runs.back().draw == &d && runs.back().whole == whole) {
            runs.back().count += 3;
        } else {
            runs.push_back({&d, i, 3, whole});
        }

        // A plain fill is moved out to the edges.
        if (!s.textured) {
            to_edges(&placed[i], whole, target);
        }

        // The whole target's triangles are not narrowed.
        if (whole) {
            continue;
        }

        // The picture's triangles are narrowed into its middle.
        for (std::uint32_t j = i; j < i + 3; ++j) {
            placed[j].x *= target.picture_scale_x;
        }
    }
}

void DirectRenderer::draw_runs(const std::vector<DrawRun>& runs, RenderState& state) {
    // Each run draws its part of its draw, with its own scissor.
    for (const DrawRun& r : runs) {
        m_whole_target = r.whole;
        draw(
            DirectDraw{
                r.draw->state,
                r.first,
                r.count,
                r.draw->mobys,
                r.draw->centre_x,
                r.draw->centre_y,
                r.draw->clear_depth,
                r.draw->snapshot,
                r.draw->screen
            },
            state
        );
    }

    m_whole_target = true;
}

void DirectRenderer::carry_held(const std::vector<std::uint32_t>& hold_targets) {
    const auto& vertices = m_painter->vertices();
    std::vector<DirectDraw> carried;
    std::vector<DirectVertex> carried_vertices;

    // Carry the held draws, with their vertices, to the part after the world.
    for (const DirectDraw& d : m_painter->draws()) {
        // Only a held draw is carried.
        if (is_held(d, hold_targets)) {
            DirectDraw c = d;

            c.first = static_cast<std::uint32_t>(carried_vertices.size());
            carried_vertices.insert(
                carried_vertices.end(),
                vertices.begin() + d.first,
                vertices.begin() + d.first + d.count
            );
            carried.push_back(c);
        }
    }

    m_painter->clear();

    // Hand the carried draws back to the painter.
    if (!carried.empty()) {
        m_painter->carry(std::move(carried), std::move(carried_vertices));
    }
}

}  // namespace openrac::renderer
