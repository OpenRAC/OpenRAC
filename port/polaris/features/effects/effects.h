// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The world's effect quads (FrameInput::effects): what the game's draw callbacks draw (glows, beams,
// shadows, the space scenes' pictures), each in the state the game gave it (EffectState). The strips
// (FrameInput::strips: seas, liquids, glints) are drawn first, the same way.
//
// The liquids (EffectPart::Liquids) are a pass of their own after the ties: the strips the game draws
// before the mobys, with depth written where their state says. Drawn with the effects, after the
// mobys, a sea would cover the mobys' glow faces and blended parts in front of it (Umbris's lamps and
// the bolts' glints).

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "polaris/core/framebuffer.h"
#include "polaris/core/renderer.h"
#include "polaris/core/shader.h"
#include "polaris/features/direct/gs.h"
#include "polaris/gpu/buffer.h"
#include "polaris/gpu/draw_state.h"
#include "polaris/gpu/vertex_inputs.h"

namespace openrac::renderer {

struct GpuBlend;  // direct.h

// Which of the frame's strips and quads a pass draws.
enum class EffectPart : std::uint8_t {
    All,      // every strip, then every quad
    Opaque,   // depth-writing draws that replace the destination colour
    Liquids,  // only the strips drawn before the mobys (EffectStrip::before_mobys)
    Rest,     // the strips that are not, then every quad but the sky's sprites
    Sky,      // only the sky's sprites (EffectQuad::sky), between the sky's shells
};

// A quad's texture coordinates (s, t over TEX0's size) on the texture of an off-screen
// target the 2D path drew at TEX0's block, which spans kOffscreenPixels chip pixels across and
// down with its first row on top. Up Your Arsenal's frame copy (effect texture -1, 256 x 256) is
// sampled so by the world's quads.
std::array<float, 2> offscreen_target_st(std::uint64_t tex0, float s, float t);

// A frame-copy strip's texture coordinates (EffectStrip::frame_copy: s, t over the game's picture,
// t down from its top, as Up Your Arsenal's 0x00403F20 projects a point) on the native snapshot of
// the target, which spans the whole target with its first row at the bottom. On a target wider
// than the picture the game's picture is the target's middle, `picture_scale_x` of its width.
std::array<float, 2> frame_copy_st(float s, float t, float picture_scale_x);

// Up Your Arsenal's heat haze (the Galactic Rangers' dropship's thrusters, Veldin's 0x003C8400 and
// its copies in the other levels) draws each patch as two square strips at the same place: a mask
// of effect texture 0x3B that keeps the colour and writes only the destination alpha, then the
// frame copy blended in by that alpha,
// its ST the corners' places in the picture pushed outwards. The window draws each such pair as a
// round patch of the native heat haze (Haze): its centre, its radius (half the square's side, in
// the game's units) and its strength from the mask's alpha, which fades as the patch drifts away.
// Moves those pairs' patches into `haze` (x, y, z, radius, strength) and leaves the pairs out of
// `strips`; a frame-copy strip without its mask stays.
void frame_copy_haze(
    std::vector<EffectStrip>& strips,
    std::span<const EffectVertex> vertices,
    std::vector<std::array<float, 5>>& haze
);

// How a strip is weighed by the alpha a mask strip under it writes, for the two to be one draw.
enum class StripLayers : std::uint8_t {
    None,   // Not such a pair: each strip is drawn by its own state.
    Add,    // Cs Ad + Cd.
    Boost,  // (Cd - Cs) Ad + Cd: brighter, but for what Cs takes away.
};

// How `light` is weighed by `mask`, the strip right before it. Up Your Arsenal's layered water (the
// lava, the acid, the pools) draws its light so: a strip that writes only the frame's alpha, up to
// 0xFF (0x80 = 1.0), then one over the same corners blended by it. The frame's alpha stops at 1.0
// and no blend factor is 1 + Ad, so the renderer draws the pair as one, the mask sampled in the
// shader. None for any pair that differs in more than its blend and texture coordinates.
StripLayers strip_layers(
    const EffectStrip& mask, const EffectStrip& light, std::span<const EffectVertex> vertices
);

// Whether `quad` may be drawn in the opaque pass: it writes depth, and its depth test, blend and
// alpha test leave every pixel opaque.
bool opaque_effect_quad(const EffectQuad& quad);

// A material-owned mesh for one strip; counts let core keep its existing rendering statistics.
struct EffectMesh {
    std::size_t handle = 0;      // The material's handle of the mesh.
    std::uint64_t vertices = 0;  // The vertices the mesh draws, for the statistics.
    std::uint32_t draws =
        0;  // Zero suppresses the original strip without drawing replacement work.
};

// Sampled background captured before this draw, at the world target's extent.
struct EffectSceneSnapshot {
    unsigned colour = 0;  // The colour snapshot's GPU texture, 0 for none.
    unsigned depth = 0;   // The depth snapshot's GPU texture, 0 for none.
    int width = 0;        // The snapshot's width in pixels.
    int height = 0;       // The snapshot's height in pixels.
};

// Optional material extension supplied by enhanced rendering. Core owns no Vulkan dependency.
class EffectMaterial {
public:
    virtual ~EffectMaterial() = default;
    // Returns the fragment source added to the effect shader.
    [[nodiscard]] virtual std::string fragment_source() const = 0;

    // Returns the vertex source added to the effect shader; empty keeps the plain vertex stage.
    [[nodiscard]] virtual std::string vertex_source() const { return {}; }

    // Optional exact specialisation for surface-zero quads using the unextended effect vertex.
    // Providers opt in only when that vertex and this fragment preserve their full quad behaviour.
    [[nodiscard]] virtual std::optional<std::string> quad_fragment_source() const {
        return std::nullopt;
    }

    // The same specialisation is exact for surface-zero strips with UV animation disabled.
    [[nodiscard]] virtual bool plain_strips_supported() const { return false; }

    // Binds the material's inputs for the quads; by default as bind does for surface 0.
    virtual void bind_quads(
        const Shader& shader, const FrameInput& input, const EffectSceneSnapshot& scene
    ) {
        bind(shader, 0, input, {}, scene);
    }

    // Return a mesh handle when the material replaces this strip's triangle stream.
    virtual std::optional<EffectMesh> mesh(const EffectStrip&, std::span<const EffectVertex>) {
        return std::nullopt;
    }

    // Upload the small per-pass instance stream after collecting strips, before any draws.
    virtual void upload_meshes() {}

    // Snapshot the scene before any effects draw, only when a replacement mesh is visible.
    virtual EffectSceneSnapshot prepare_scene(const FrameInput&, const RenderTarget&, unsigned) {
        return {};
    }

    // Opts into deferred snapshot and draw recording after material simulation and geometry
    // preparation.
    [[nodiscard]] virtual bool prepares_colour_chain() const { return false; }

    // Publish per-pass counters after drawing, avoiding work on every material bind.
    virtual void finish_pass() {}

    // Draw an earlier mesh handle using the material's resident geometry.
    virtual void draw_mesh(const Shader&, const EffectMesh&, const gpu::DrawState&) {}

    // Sets the material up. False, with `error` set, when it cannot be used.
    virtual bool init(std::string& error) = 0;
    // Runs the material's per-frame work before any effect draws (EffectRenderer::render).
    virtual void prepare(const FrameInput& input) = 0;
    // Binds the material's inputs for a draw of `surface` with `motion`, on the bound `shader`.
    virtual void bind(
        const Shader& shader,
        std::uint32_t surface,
        const FrameInput& input,
        const EffectUvMotion& motion,
        const EffectSceneSnapshot& scene
    ) = 0;
    // Frees the material's GPU objects.
    virtual void release() = 0;
};

// The bucket renderer that draws the world's effect strips and quads (the file comment), one part
// of them (EffectPart) for each instance. It owns its shaders, buffers and optional material.
class EffectRenderer : public BucketRenderer {
public:
    // Makes a renderer named `name` for `part` in `bucket`. With `split_opaque`, the opaque strips
    // and quads are left to a separate opaque part.
    explicit EffectRenderer(
        std::string name = "effects",
        EffectPart part = EffectPart::All,
        Bucket bucket = Bucket::Particles,
        std::unique_ptr<EffectMaterial> material = {},
        bool split_opaque = false
    )
        : BucketRenderer(std::move(name), bucket),
          m_part(part),
          m_material(std::move(material)),
          m_split_opaque(split_opaque) {}

    // Builds the shaders and buffers. False, with `error` set, when the effect shader fails.
    bool init(RenderState& state, std::string& error) override;
    // Collects this part's strips and quads into one buffer and records their draws.
    void render(const FrameInput& input, RenderState& state) override;
    // Draws the opaque part's strips and quads into the depth buffer only.
    void render_depth(const FrameInput& input, RenderState& state) override;

    // True without a material, else as the material says.
    bool prepares_colour_chain() const override {
        return !m_material || m_material->prepares_colour_chain();
    }

    // A bucket-level GPU query would hide the snapshot and draw queries inside the bucket.
    bool owns_gpu_timing() const override {
        return m_material && m_material->prepares_colour_chain();
    }

    // Prepares geometry before declaring snapshots and retaining owned draw metadata.
    [[nodiscard]] Result<void> record_colour(const FrameInput& input, RenderState& state) override;
    // Frees the material, shaders and buffers.
    void release() override;

private:
    // What a draw samples: a texture of the pool, or a GPU texture the frame drew (a panel of the 2D
    // path's, the frame copy). Neither: nothing to sample.
    struct EffectTexture {
        TextureHandle image = 0;  // The pool's texture; 0 for none.
        unsigned drawn = 0;       // The GPU texture the frame drew; 0 for none.
        bool operator==(const EffectTexture&) const = default;
    };

    // A run of quads drawn as one (pair_quads): its two pool textures (second 0 for none).
    struct QuadPair {
        TextureHandle first = 0, second = 0;
    };

    // Draw metadata is shared by preparation and deferred recording within the enclosing chain.
    struct PreparedEffects {
        std::vector<int> strip_counts;  // Expanded stream counts, in accepted strip order.
        std::vector<std::optional<EffectMesh>> meshes;  // Matching resident-material mesh handles.
        std::size_t quads_from = 0;                     // First quad vertex after expanded strips.
        bool quads = false;                             // True when this part draws quads.
        std::vector<TextureHandle> images;              // FrameInput::effect_images in the pool.
        // Per quad of FrameInput::effects: what it samples (a frame copy: the pass's snapshot).
        std::vector<EffectTexture> quad_textures;
        // Per quad of FrameInput::effects: its pair run (pair_quads), or none.
        std::vector<QuadPair> quad_pairs;
        // Per source quad, true when its projected rectangle may cover a sample.
        std::vector<bool> quad_visible;
        // Per strip of FrameInput::strips: how it and the next are one draw; empty when none are.
        std::vector<StripLayers> layers;
    };

    // What the recorded draws read: the target, the scene snapshot and the frame copy.
    struct EffectDrawInputs {
        RenderTarget target;        // The target the effects draw into.
        EffectSceneSnapshot scene;  // The material's snapshot of the scene.
        unsigned frame_copy = 0;    // Background for the game's frame-copy strips and quads.
    };

    // The texture unit of a pair run's second texture (tex_T2 in the quads' shader).
    static constexpr unsigned kPairUnit = 2;
    // The vertex input location of the pair byte (effect.vert's `pair`).
    static constexpr unsigned kPairLocation = 4;

    // The mask strip's vertex input locations (effect.vert's `mask_st` and `mask_alpha`).
    static constexpr unsigned kMaskStLocation = 5;
    static constexpr unsigned kMaskAlphaLocation = 6;

    // Per strip of the frame, how it and the next are one draw (strip_layers); empty when none are.
    // The first pair builds their shader, so a game without them pays nothing.
    std::vector<StripLayers> pair_layers(const FrameInput& input);
    // Builds the layered strips' shader; on failure the strips stay two draws.
    void build_layer_shader();
    // Makes m_layer_inputs read the vertices from `light` on, and beside them the mask's from `mask`.
    void make_layer_inputs(std::size_t mask, std::size_t light);

    // Finds runs of quads that take turns with two textures and differ in nothing else (a field of
    // sparks of two images): each run is then one draw, its second texture on kPairUnit, picked per
    // vertex (Vertex::pair). `textures`: what each quad samples. Empty when this frame cannot pair.
    std::vector<QuadPair> pair_quads(
        const FrameInput& input, RenderState& state, std::span<const EffectTexture> textures
    ) const;

    // A run of quads pair_quads is growing, and the pairs it has given so far.
    struct PairRun {
        std::vector<QuadPair> pairs;     // Per quad of the frame: its pair run, or none.
        std::vector<std::size_t> quads;  // The run's quads, by index.
        QuadPair textures{};             // Its two textures (second 0: none yet).
        AlphaScale scale{};              // Its first texture's alpha scale.
    };

    // Whether this frame's quads may go in pair runs (pair_quads).
    [[nodiscard]] bool pairs_allowed(const FrameInput& input, RenderState& state) const;
    // Whether `q`, which samples `texture`, may go in a pair run: a texture of the pool that is not
    // animated, and no alpha test that needs a shader of its own.
    static bool may_pair(const EffectQuad& q, const EffectTexture& texture, RenderState& state);
    // Gives the quads of `run` their pair when it has two textures, and starts an empty run.
    static void close_pair_run(PairRun& run);
    // Grows the frame's runs into `run`; true when any run had two textures.
    bool grow_pair_runs(
        const FrameInput& input,
        RenderState& state,
        std::span<const EffectTexture> textures,
        PairRun& run
    ) const;
    // A batch's state as draw_prepared keys it (effects_draw.cpp).
    struct DrawState;
    // The steps of one draw_prepared and what they share (effects_draw.cpp).
    struct DrawPass;

    // True when the shader that draws the quads (begin_quads) reads the pair runs' second texture.
    [[nodiscard]] bool quads_read_pairs() const;

    // Binds the second texture of `wanted`'s pair run (its `pair`) on kPairUnit with its material's
    // filtering and wrapping.
    void bind_pair_texture(RenderState& state, const DrawState& wanted);

    // Queues scene snapshots and their colour consumers, or retains immediate unknown materials.
    void record_colour(
        const FrameInput& input,
        RenderState& state,
        const std::shared_ptr<const PreparedEffects>& prepared
    );
    // record_colour's callback: the scene snapshot and frame copy the draws read, then the draws,
    // in a colour pass of their own when `shared`.
    void record_draws(
        const FrameInput& input,
        RenderState& state,
        const std::shared_ptr<const PreparedEffects>& prepared,
        bool shared
    );
    // Records the fused batching loop with prepared, frame-owned geometry.
    // Hot path: keeps the size and nesting of effect batching, which keeps the draw order.
    void draw_prepared(
        const FrameInput& input,
        RenderState& state,
        const PreparedEffects& prepared,
        const EffectDrawInputs& reads,
        bool has_colour_pass
    );
    // Orders shared material inputs once per selected effect shader, after provider bindings are
    // installed.
    void prepare_colour_reads();
    // Binds `shader`, looks up its uniforms and sets the camera; the applied state is reset.
    void use_shader(Shader& shader, const Mat4& view_projection, const Mat4& view);
    // Makes `inputs` read the vertex buffer from vertex `first` on, by `indices` if there are any.
    void make_inputs(gpu::VertexInputs& inputs, std::size_t first, unsigned indices = 0) const;

    // init's steps: the effect shader (false when not even the plain one builds), the quads'
    // shader from a material's plain source, the alpha-tested quads' and the untextured quads'.
    bool build_effect_shader(const std::string& original_fragment, std::string& error);
    void build_quad_shader(const std::string& original_fragment, std::string& error);
    // True when the material's quads need a program of their own: its plain quad source differs
    // from its full one, or it has a vertex stage.
    [[nodiscard]] bool quad_shader_needed() const;
    void build_tested_shader(const std::string& tested_fragment, std::string& error);
    void build_untextured_shader(std::string& error);

    // render's steps: whether this part draws quads; the material's preparation; the pass's
    // state; a strip's vertex; the strips' and quads' triangles into m_vertices; their upload.
    [[nodiscard]] bool draws_quads(const FrameInput& input) const;
    void prepare_material(const FrameInput& input);
    void begin_colour_pass(const FrameInput& input, const RenderState& state);
    struct Vertex;
    static Vertex vertex_of(const EffectVertex& e);
    void append_strip_triangles(
        const EffectStrip& strip, const FrameInput& input, const RenderState& state
    );
    void append_strips(
        const FrameInput& input,
        const RenderState& state,
        std::vector<int>& strip_counts,
        std::vector<std::optional<EffectMesh>>& material_meshes
    );
    void append_quads(
        const FrameInput& input,
        const RenderState& state,
        std::span<const EffectTexture> quad_textures,
        const std::vector<QuadPair>& quad_pairs,
        const std::vector<bool>& quad_visible
    );
    // append_quads' step: one quad piece of four corners, in the buffer's corner order.
    void push_quad_piece(std::span<const EffectVertex, 4> corners, std::uint8_t pair);
    void upload_vertices(bool quads);
    // The strips' and quads' triangles in m_vertices, sent, and what draw_prepared needs of them.
    PreparedEffects prepare_geometry(const FrameInput& input, RenderState& state, bool quads);

    // render_depth's steps: the strips' and quads' positions, the depth pass's state, its draws
    // (the quads from `quad_start` with the near cut).
    void append_depth_strips(const FrameInput& input);
    void append_depth_quads(const FrameInput& input, RenderState& state);
    void bind_depth_pass(const FrameInput& input, const RenderState& state);
    void draw_depth(const FrameInput& input, RenderState& state, int quad_start);
    // Grows the quad index buffer to cover at least `quads` quads.
    void reserve_quad_indices(std::size_t quads);
    // The GPU texture of the panel the 2D path drew where `quad`'s texture word says, or 0.
    static unsigned panel_texture(const EffectQuad& quad);
    // The pool's textures of the tick's images (FrameInput::effect_images), each made the first
    // time it is drawn; 0 for one without pixels.
    static std::vector<TextureHandle> image_textures(const FrameInput& input, RenderState& state);
    // What `quad` samples (EffectQuad's order), `images` being image_textures'. Nothing for an
    // untextured quad, a frame copy or a texture that is not there.
    static EffectTexture quad_texture(
        const EffectQuad& quad, std::span<const TextureHandle> images, RenderState& state
    );
    // Cuts a strip the game's program cuts (EffectStrip::cut) into m_cut_vertices, as the
    // program does; false (and nothing cut) for any other strip.
    bool cut_strip(const EffectStrip& strip, const FrameInput& input);
    // Whether this pass draws a strip that samples the frame copy (EffectStrip::frame_copy).
    bool draws_frame_copy(const FrameInput& input) const;
    // Copies the target as drawn so far and returns the sampled texture, or zero on failure.
    unsigned snapshot_frame_copy(const RenderTarget& target);
    // Binds `texture` (unless `untextured`) with the state's filter and wrap, and sets the texture
    // function, blend and depth comparison (effect_gpu_state). False when a textured draw has
    // nothing to sample.
    bool apply(
        const EffectState& material,
        const EffectTexture& texture,
        bool untextured,
        RenderState& state
    );

    // apply's steps: a texture the frame drew, clamped and linear; a pool texture with the state's
    // filter and wrap (both return the texture's alpha scale: 0.5 for one whose alpha is 0..255
    // with 0x80 as 1); the texture function; the material's blend, or none.
    float bind_drawn(unsigned drawn);
    float bind_image(const EffectGpuState& wanted, TextureHandle image, RenderState& state);
    void apply_combine(const EffectGpuState& wanted, float scale);
    void apply_blend(const EffectState& material, const EffectGpuState& wanted);
    // Sets the blend and what the shader does to the source first.
    void set_blend(const GpuBlend& blend);

    // One vertex of the shared buffer, as the effect shader reads it.
    struct Vertex {
        // The position.
        float x, y, z;
        // The texture coordinates.
        float s, t;
        // The colour, 0x80 as 1.
        std::uint8_t r, g, b, a;
        // 0xFF: the quad samples its pair run's second texture (kPairUnit), else 0.
        std::uint8_t pair = 0;
        std::uint8_t unused[3]{};  // Padding.
    };

    // Whether this pass draws `strip` (m_part).
    bool draws(const EffectStrip& strip) const;
    // Whether this pass draws `quad` (m_part).
    bool draws(const EffectQuad& quad, const FrameInput& input) const;

    // What the last draw set, so a draw with the same state sets nothing again.
    struct AppliedState {
        EffectTexture texture{};     // The bound texture.
        EffectGpuState sampling{};   // The state its filter and wrap were set from.
        std::optional<Blend> blend;  // The blend set.
        int tcc = -1;                // The shader's tcc.
        int tfx = -1;                // The shader's tfx.
        float alpha_scale = -1.0f;   // The shader's texture alpha scale.
    } m_applied;

    // How the next draw is put into the target, across shader changes.
    gpu::DrawState m_draw_state;

    // The strips and quads this instance draws.
    EffectPart m_part = EffectPart::All;
    // The pass's snapshot of the target for the frame-copy strips (snapshot_frame_copy).
    FrameBuffer m_frame_copy;
    // The effect shader, with the material's sources when it has one.
    Shader m_shader;
    // m_shader was built with the pair runs' second texture (OPENRAC_EFFECT_PAIR).
    bool m_pair_shader = false;
    // The opaque part's depth-only shader (render_depth).
    Shader m_depth_shader;
    // The quads' shader from the material's plain quad source; 0 when the quads use m_shader.
    // It reads the pair runs' second texture too.
    Shader m_quad_shader;
    // The quads whose alpha test keeps some pixels: the quads'
    // shader with the alpha test kept (the others compile it out, EffectStaticControls).
    // m_test_plain: built from the material's plain quad source, bound as m_quad_shader is.
    Shader m_test_shader;
    bool m_test_plain = false;
    bool m_effect_vertices_deformed = false;
    // The untextured quads (EffectQuad::untextured): the same fragment with `textured` a uniform
    // (0 here), not compiled to 1 as EffectStaticControls does for the textured shaders.
    Shader m_untextured_shader;
    // The layered strips (StripLayers), built when the first is drawn; 0 until then or when it
    // failed (m_layer_tried).
    Shader m_layer_shader;
    bool m_layer_tried = false;
    // The shader use_shader bound last; it owns none.
    Shader* m_active_shader = nullptr;
    bool m_colour_reads_ready = false;  // Reset whenever the effect pass changes its shader.
    // The optional material from enhanced rendering; none draws with the plain shaders.
    std::unique_ptr<EffectMaterial> m_material;
    // True when a separate opaque part draws the opaque strips and quads (draws).
    bool m_split_opaque = false;
    // The frame's texture filter, from FrameInput::texture_filter.
    TextureFilter m_texture_filter = TextureFilter::Normal;
    // The uniform locations of the shader in use (use_shader); -1 for one it lacks.
    int m_view_projection = -1;
    int m_textured = -1, m_tcc = -1, m_tfx = -1, m_tex_alpha_scale = -1;
    int m_fog_enable = -1, m_alpha_test = -1, m_alpha_ref = -1, m_alpha_keep_failing = -1;
    int m_view = -1, m_fog_colour = -1, m_fog_line = -1;
    std::vector<EffectVertex> m_cut_vertices;  // A cut strip's triangles (strip_clip.h).
    std::vector<EffectVertex> m_cut_quad;      // A quad cut at the near plane (strip_clip.h).
    int m_near_cut = -1;                       // The near_cut uniform's location.
    bool m_quads_near_cut = false;  // The value of effect.vert's near_cut for the shader in use.
    // The blend's source scale and FIX uniforms' locations.
    int m_source_scale = -1, m_source_fix = -1;
    // The shared vertex buffer and how the shaders read it.
    gpu::VertexInputs m_inputs;
    gpu::Buffer m_stream;  // The vertices of the frame.
    // The same for a layered strip, with its mask's vertices beside its own.
    gpu::VertexInputs m_layer_inputs;
    // The same for the quads, which have an index buffer.
    gpu::VertexInputs m_quad_inputs;
    gpu::Buffer m_quad_indices;
    std::size_t m_quad_capacity = 0;  // The quads the index buffer covers.
    // Per input quad, the four-corner pieces it went into the buffer as (1, or 2 when cut at the
    // near plane), and all of them added up.
    std::vector<std::uint8_t> m_quad_pieces;
    std::size_t m_quad_piece_total = 0;
    std::vector<Vertex> m_vertices;  // The frame's triangles, kept for their storage.
};

}  // namespace openrac::renderer
