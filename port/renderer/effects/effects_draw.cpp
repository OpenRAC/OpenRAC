// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// EffectRenderer's fused strip/quad recorder, preserving shared batch state and material order.

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <source_location>
#include <stdexcept>
#include <tuple>
#include <unordered_set>
#include <vector>

#include "common/env.h"
#include "common/stats.h"
#include "renderer/direct/direct.h"
#include "renderer/direct/gs.h"
#include "renderer/effects/effect_state.h"
#include "renderer/effects/effects.h"
#include "renderer/frame/raster_pass.h"
#include "renderer/gl/gl.h"
#include "renderer/settings/render_opt.h"
#include "renderer/textures/texture_pack.h"

namespace openrac::renderer {
using namespace gl;

namespace {

// Key only the sampler and blend controls that EffectRenderer::apply reads.
void normalize_quad_state(std::uint64_t& tex1, std::uint64_t& clamp, std::uint64_t& alpha) {
    const auto filter = gs::Tex1::decode(tex1);
    const bool linear_min = filter.mmin == 1 || filter.mmin == 4 || filter.mmin == 5;

    tex1 = (std::uint64_t(filter.mmag) << 5) | (std::uint64_t(linear_min) << 6)
           | (std::uint64_t(filter.mipmapped()) << 7);

    const auto wrap = gs::Clamp::decode(clamp);

    clamp = std::uint64_t(wrap.wms != gs::Wrap::Repeat)
            | (std::uint64_t(wrap.wmt != gs::Wrap::Repeat) << 2);

    // FIX only participates in the blend when C selects it.
    alpha &= gs::Alpha::decode(alpha).c == 2 ? 0xFF000000FFull : 0xFFull;
}

// OPENRAC_STRIP_ONLY=TBP,...: one layer alone, by its texture's block (PS2 model checks). Read
// the first time a strip asks.
const std::set<std::uint32_t>& strip_only_blocks() {
    static const std::set<std::uint32_t> only = [] {
        std::set<std::uint32_t> blocks;
        const std::string text{env::value(env::Var::StripOnly).value_or("")};

        // A comma-separated list of texture blocks; each pass reads one number.
        for (std::size_t pos = 0; pos < text.size();) {
            blocks.insert(static_cast<std::uint32_t>(std::stoul(text.substr(pos))));
            const std::size_t comma = text.find(',', pos);

            pos = comma == std::string::npos ? text.size() : comma + 1;
        }

        return blocks;
    }();

    return only;
}

}  // namespace

// ---- Ordered effect draws ----

// A batch's GS state: the draws that share it are one draw.
struct EffectRenderer::DrawState {
    std::uint64_t tex0, tex1, clamp, alpha;
    std::uint32_t tbp, cbp, surface;
    EffectUvMotion motion{};
    bool fogged = false;
    std::array<float, 4> fog{};
    std::uint32_t fog_colour = 0;
    // A quad's TEST from the list (EffectQuad::registers; 0 none) and whether it writes Z.
    std::uint64_t test = 0;
    bool z_write = false;
    // A strip sent before the mobys that writes no Z (before_mobys_writes_z: its ZBUF masks
    // it, its TEST keeps only the colour, or its list gives no sign of a surface): colour only.
    bool z_masked = false;
    // An untextured quad (EffectQuad::untextured): drawn by m_untextured_shader, no texture.
    bool untextured = false;
    // A strip that samples the frame copy (EffectStrip::frame_copy): the pass's snapshot.
    bool frame_copy = false;
    // A pair run's second texture (PreparedEffects::quad_pairs; tbp is then its first), or 0.
    std::uint32_t pair = 0;
    // A native quad (EffectQuad::native): its state and its image's pool texture (0 none)
    // instead of the words above, which stay 0.
    bool native = false;
    EffectState material{};
    TextureHandle image = 0;
    bool operator==(const DrawState&) const = default;
};

// The steps of one draw_prepared and what they share: the strips, then the quads, gathered into
// batches of one GS state each, every batch one draw.
struct EffectRenderer::DrawPass {
    // The draw being gathered: its first vertex and count.
    struct Batch {
        GLint first = 0;    // Its first vertex (or index, drawn indexed).
        GLsizei count = 0;  // How many vertices (or indices) it has.
    };

    EffectRenderer& r;                         // The renderer drawing.
    const FrameInput& input;                   // The frame.
    RenderState& state;                        // The pool, the stats.
    const PreparedEffects& prepared;           // What render prepared.
    const EffectDrawInputs& reads;             // What the draws read.
    Mat4 view_projection{};                    // The camera's.
    bool has_colour_pass = false;              // Inside the colour chain's pass.
    bool cut = false;                          // The clip distance turned on (begin).
    bool clamp = false;                        // The depth clamp turned on (begin).
    bool reuse_uploads = false;                // Uploads may reuse matching content.
    std::uint64_t reused_uploads = 0;          // Uploads that needed no transfer.
    std::uint64_t reused_bytes = 0;            // Their bytes.
    Batch batch;                               // The draw being gathered.
    std::optional<DrawState> set;              // The state the GL has now.
    bool fog_on = false;                       // The fog uniforms are on.
    bool quad_indices = false;                 // The quads draw through indices.
    bool quads_declared = false;               // The quads' pass is declared.
    bool pair_bound = false;                   // The pair unit holds a texture.
    bool drawable = true;                      // The state has its texture (add).
    std::vector<TextureHandle> native_images;  // The native images' pool textures.
    GLint at = 0;                              // The next vertex in the stream.
    std::size_t strip_index = 0;               // The next prepared strip.
    unsigned plain_strips = 0;                 // Strips drawn by the plain shader.
    unsigned strip_switches = 0;               // Shader switches among the strips.
    Shader* quad_shader = nullptr;             // The quads' shader (begin_quads).
    unsigned tested_quads = 0;                 // Quads drawn with an alpha test.
    unsigned texture_splits = 0;               // Quad batches split by the texture.
    unsigned sampler_splits = 0;               // By the sampler.
    unsigned blend_splits = 0;                 // By the blend.
    unsigned paired_quads = 0;                 // Quads on a pair's second texture.
    std::optional<stats::Scope> quad_timing;   // The quads' GPU time, to the end.

    // Starts a pass of `renderer` over `frame`, with what render prepared and the draws read.
    DrawPass(
        EffectRenderer& renderer,
        const FrameInput& frame,
        RenderState& render_state,
        const PreparedEffects& prepared_effects,
        const EffectDrawInputs& draw_reads
    )
        : r(renderer),
          input(frame),
          state(render_state),
          prepared(prepared_effects),
          reads(draw_reads),
          view_projection(multiply(frame.camera.projection, frame.camera.view)) {}

    // Sets the pass's GL state: the target, the depth test, the near cut and the depth clamp, the
    // effect shader and the vertex stream; then empties the pair unit.
    void begin() {
        glBindFramebuffer(GL_FRAMEBUFFER, reads.target.framebuffer);
        glViewport(0, 0, reads.target.width, reads.target.height);
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_CULL_FACE);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_GEQUAL);  // reversed depth
        r.m_depth_function = GL_GEQUAL;
        glDepthMask(
            r.m_part == EffectPart::Liquids || r.m_part == EffectPart::Opaque ? GL_TRUE : GL_FALSE
        );
        // Depth clamp keeps quads past the far plane (the GS has none: Drek's Fleet's backdrop
        // lies ~7000 units away) and strips nearer than the near plane (the game's strip programs
        // keep a liquid's surface up to the camera). Clamp drops the near plane, so effect.vert's
        // clip distance cuts each where it should (near_cut): without it a strip passing the
        // camera, as a rocket pack's trail, stretched over the screen on desktop GL. Vulkan cuts
        // at the distances the shader writes without being asked.
        cut = gl::clip_distance_available();

        // The near cut needs the shader's clip distance switched on, where the backend has it.
        if (cut) {
            glEnable(GL_CLIP_DISTANCE0);
        }

        clamp = !input.depth_clamp && gl::depth_clamp_available() && (cut || gl::is_vulkan());

        // Depth clamp, unless the frame has it on already, and only where the near plane is still
        // cut.
        if (clamp) {
            glEnable(GL_DEPTH_CLAMP);
        }

        r.m_quads_near_cut = false;
        r.use_shader(r.m_shader, view_projection, input.camera.view);
        glBindVertexArray(r.m_vao);
        glBindBuffer(GL_ARRAY_BUFFER, r.m_vbo);
        glActiveTexture(GL_TEXTURE0);

        static const bool& upload_reference = stats::probe(
            "OPENRAC_VK_EFFECT_UPLOAD_REUSE_OFF",
            "Reference: copy and hash every effect texture upload"
        );

        reuse_uploads = gl::is_vulkan() && !upload_reference;
        // The pair unit holds nothing outside a pair run's draws: a draw declares only its own
        // textures.
        pair_bound = r.m_pair_shader || r.m_quad_shader.id() != 0;

        // A pair texture left bound by the last pass is cleared before the first draw.
        if (pair_bound) {
            unbind_pair();
        }

        // The pool textures of the tick's native images (FrameInput::effect_images), made the
        // first time a quad samples one: the pixels are the capture's own, never game memory.
        native_images.resize(input.effect_images.size());
    }

    // Puts `image` in the pool, or on Vulkan reuses an upload whose content already matches.
    void upload(const ImageUpload& image) {
        const profiling::Zone trace("Effects texture upload");

        // Vulkan may reuse uploads whose content already matches.
        if (reuse_uploads) {
            // Count only uploads that avoided a new transfer.
            if (state.textures.upload_cached(image)) {
                ++reused_uploads;
                reused_bytes += image.data.size();
            }
        } else {
            state.textures.upload(image);
        }
    }

    // The GS fog of a strip whose program applies it (EffectStrip::fogged); none for the others.
    void set_fog(bool fogged, const std::array<float, 4>& line, std::uint32_t colour) {
        // Unfogged batches need no repeated fog uniforms.
        if (!fogged && !fog_on) {
            return;
        }

        fog_on = fogged;
        glUniform1i(r.m_fog_enable, fogged ? 1 : 0);
        glUniform4f(r.m_fog_line, line[0], line[1], line[2], line[3]);
        glUniform3f(
            r.m_fog_colour,
            static_cast<float>(colour & 0xFF),
            static_cast<float>((colour >> 8) & 0xFF),
            static_cast<float>((colour >> 16) & 0xFF)
        );
    }

    // Draws the batch once, as it is.
    void draw_batch() {
        // Quads draw through the index buffer, six indices a quad; strips draw their vertices.
        if (quad_indices) {
            const auto offset = static_cast<std::uintptr_t>(batch.first) * sizeof(std::uint32_t);

            glDrawElements(
                GL_TRIANGLES,
                batch.count,
                GL_UNSIGNED_INT,
                // NOLINTNEXTLINE(performance-no-int-to-ptr): GL takes the index offset as a pointer
                reinterpret_cast<const void*>(offset)
            );
        } else {
            glDrawArrays(GL_TRIANGLES, batch.first, batch.count);
        }

        state.stats.draw_calls++;
        state.stats.triangles += static_cast<std::uint64_t>(batch.count / 3);
    }

    // Draws the batch, set to `applied`, by the passes its alpha test and writes plan
    // (effect_passes).
    void draw_alpha_passes(const DrawState& applied) {
        // A quad drawn with the list's TEST and ZBUF, as the chip draws it: the pixels that
        // pass the alpha test with every write (Z unless ZMSK), then, as OpenGOAL does, those
        // that fail with what AFAIL still writes. Going Commando's sparks and flames: GEQUAL
        // 0x60, the failing pixels colour only. ATST NEVER needs no shader's alpha test: every
        // pixel fails, and only what AFAIL keeps is written. Going Commando's nanotech orb
        // draws its glow and the crate's glass faces so (TEST 0x53001: NEVER, RGB_ONLY, ZBUF
        // without ZMSK): colour only, no Z. Taken as passing, with Z, the glass faces hid the
        // orb's sparks inside the crate. A native quad's material says the same in its terms.
        const profiling::Zone trace("Effects draw batch");

        const AlphaTest test = applied.native ? applied.material.alpha_test
                                              : alpha_test_from_gs(gs::Test::decode(applied.test));
        const std::uint8_t writes = applied.native ? applied.material.colour_writes : kWriteColour;

        // The untextured shader keeps the alpha test in its source too (it is not built with
        // EffectStaticControls): a native untextured quad's test runs there.
        const bool tested = r.m_active_shader == &r.m_test_shader
                            || (applied.native && r.m_active_shader == &r.m_untextured_shader);
        const EffectPasses passes = effect_passes(test, applied.z_write, writes, tested);

        // Each planned draw takes its test, the pixels it keeps and its writes.
        for (std::size_t i = 0; i < passes.count; ++i) {
            const EffectPass& pass = passes.pass[i];

            glUniform1i(r.m_alpha_test, pass.alpha_test);
            glUniform1f(r.m_alpha_ref, static_cast<float>(test.reference));
            glUniform1i(r.m_alpha_keep_failing, pass.keep_failing ? 1 : 0);
            glColorMask(
                (pass.colour_writes & kWriteRed) != 0,
                (pass.colour_writes & kWriteGreen) != 0,
                (pass.colour_writes & kWriteBlue) != 0,
                (pass.colour_writes & kWriteAlpha) != 0
            );
            glDepthMask(pass.depth_write ? GL_TRUE : GL_FALSE);
            draw_batch();
        }

        glUniform1i(r.m_alpha_test, 0);
        glUniform1i(r.m_alpha_keep_failing, 0);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(GL_FALSE);
    }

    // Draws the batch, by its alpha passes where its state tests alpha or writes depth.
    void draw_batch_with_alpha_test() {
        // TEST and depth-writing batches may require separate alpha-pass and alpha-fail draws; a
        // native batch is always drawn by its passes (its channels and depth write are its own).
        if (batch.count > 0 && set && (set->native || set->test != 0 || set->z_write)) {
            draw_alpha_passes(*set);
        } else if (batch.count > 0) {
            const profiling::Zone trace("Effects draw batch");

            draw_batch();
        }
    }

    // The attachments a batch of state `applied` keeps: the depth it writes, or only reads.
    [[nodiscard]] ColourAttachments batch_attachments(const DrawState& applied) const {
        // Opaque and unmasked liquid draws, and draws that write Z, keep the depth they write.
        if (r.m_part == EffectPart::Opaque || (r.m_part == EffectPart::Liquids && !applied.z_masked)
            || applied.z_write) {
            return ColourAttachments::ColourDepth;
        }

        return ColourAttachments::ColourDepthRead;
    }

    // Records the batch as a raster pass of its own, declaring its geometry and texture.
    void record_batch() {
        RasterTexture texture{r.m_applied.offscreen};

        // The batch's own pool texture when it has one; else the offscreen panel stays bound.
        if (r.m_applied.texture && r.m_applied.texture != kOffscreenHandle) {
            const auto [name, mips] = state.textures.prepare_draw_texture(r.m_applied.texture);
            texture = {name, mips};
        }

        const RasterBuffer geometry[]{
            {r.m_vbo, r.m_vertices.size() * sizeof(Vertex)},
            {r.m_quad_indices, r.m_quad_capacity * 6 * sizeof(std::uint32_t)}
        };
        // A batch may have two alpha draws, but both borrow the same geometry and texture.
        const auto buffers = std::span(geometry).first(quad_indices ? 2 : 1);
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access): a batch has vertices only once add set its state
        const ColourAttachments attachments = batch_attachments(*set);

        raster_pass(
            r.name(),
            reads.target,
            {buffers, {&texture, 1}, attachments, r.m_material != nullptr},
            [this] { draw_batch_with_alpha_test(); }
        );
    }

    // Draws the batch gathered so far, if any, and starts an empty one.
    void flush() {
        // An empty batch has nothing to draw.
        if (!batch.count) {
            return;
        }

        // Enhanced batches use their enclosing snapshot and geometry scopes.
        if (quads_declared || (has_colour_pass && enhanced_rendering_available())) {
            draw_batch_with_alpha_test();
        } else {
            record_batch();
        }

        batch.count = 0;
    }

    // Empties the pair unit.
    void unbind_pair() {
        glActiveTexture(GL_TEXTURE0 + kPairUnit);
        glBindTexture(GL_TEXTURE_2D, 0);
        glActiveTexture(GL_TEXTURE0);
        pair_bound = false;
    }

    // Binds an older (listed) state's texture and blend, and its pair run's second texture.
    void apply_listed(const DrawState& wanted) {
        r.set_depth_function(GL_GEQUAL);
        drawable = wanted.untextured
                   || r.apply(
                       wanted.tex0,
                       wanted.tex1,
                       wanted.clamp,
                       wanted.alpha,
                       state,
                       wanted.tbp,
                       wanted.cbp,
                       wanted.frame_copy ? std::optional{reads.frame_copy} : std::nullopt
                   );

        // A pair run binds its second texture; any other state clears the pair unit.
        if (drawable && wanted.pair != 0) {
            r.bind_pair_texture(state, wanted);
            pair_bound = true;
        } else if (pair_bound) {
            unbind_pair();
        }
    }

    // Sets the GL to `wanted`: its texture, blend and depth comparison, the material's bindings,
    // the fog and a liquid's depth write.
    void install(const DrawState& wanted) {
        // A native state sets its own image, blend and depth comparison; an older untextured
        // state binds nothing (its shader does not sample), and the older states test depth as
        // the pass does.
        if (wanted.native) {
            // A native state has no pair texture.
            if (pair_bound) {
                unbind_pair();
            }

            drawable = r.apply_native(wanted.material, wanted.image, wanted.untextured, state);
        } else {
            apply_listed(wanted);
        }

        // Material bindings precede the shared descriptor read declaration.
        if (r.m_material) {
            // Plain variants retain the original surface-zero material behavior.
            if (r.m_active_shader == &r.m_quad_shader
                || (r.m_active_shader == &r.m_test_shader && r.m_test_plain)) {
                r.m_material->bind_quads(*r.m_active_shader, input, reads.scene);
            } else {
                r.m_material
                    ->bind(*r.m_active_shader, wanted.surface, input, wanted.motion, reads.scene);
            }
        }

        r.prepare_colour_reads();
        set_fog(wanted.fogged, wanted.fog, wanted.fog_colour);

        // Liquids write depth unless the strip is masked.
        if (r.m_part == EffectPart::Liquids) {
            glDepthMask(wanted.z_masked ? GL_FALSE : GL_TRUE);
        }
    }

    // Adds `count` vertices from `first` to the draw, with this state; `drawable` false when the
    // state has no texture in the pool (apply).
    void add(const DrawState& wanted, GLint first, GLsizei count, bool must_have_texture) {
        // State changes flush earlier geometry before installing the next material.
        if (!set || !(*set == wanted)) {
            flush();
            install(wanted);
            set = wanted;
        }

        // Quads without an uploaded texture must remain absent.
        if (must_have_texture && !drawable) {
            return;
        }

        // A stream gap cannot be included in the current contiguous draw.
        if (batch.count > 0 && batch.first + batch.count != first) {
            flush();
        }

        // The first accepted range establishes the next draw offset.
        if (batch.count == 0) {
            batch.first = first;
        }

        batch.count += count;
    }

    // The pool texture of native image `index` (1 on; 0 none), made once a frame.
    TextureHandle native_image_of(bool untextured, std::uint32_t index) {
        // An untextured draw, or an index the capture did not give, samples nothing.
        if (untextured || index == 0 || index > native_images.size()) {
            return 0;
        }

        TextureHandle& handle = native_images[index - 1];
        const UiImage& image = input.effect_images[index - 1];

        // Made once a frame per image; an image without pixels stays without a texture.
        if (handle == 0 && image.image) {
            handle = state.textures.ui_image(image.hash, *image.image, image.indexed.get());
        }

        return handle;
    }

    // The pool texture of a native quad's image.
    TextureHandle native_image(const EffectQuad& q) {
        return native_image_of(q.untextured, q.image);
    }

    // Uses `shader` for what follows, drawing what was gathered with the one before.
    void switch_shader(Shader& shader) {
        flush();
        r.use_shader(shader, view_projection, input.camera.view);
        set.reset();
    }

    // Sends a strip's texture uploads, drawing first what samples what they replace.
    void upload_strip_textures(const EffectStrip& strip) {
        flush();
        set.reset();

        // Each strip may carry several texture uploads before its draw.
        for (int u = 0; u < strip.upload_count; ++u) {
            const std::size_t i =
                static_cast<std::size_t>(strip.uploads) + static_cast<std::size_t>(u);

            // Malformed upload references cannot index beyond the captured frame.
            if (i < input.effect_uploads.size()) {
                upload(input.effect_uploads[i]);
            }
        }
    }

    // Draws a strip the material holds as a resident mesh, in its place in the order.
    void draw_material_strip(const EffectStrip& strip, const EffectMesh& mesh) {
        flush();
        set.reset();
        r.apply(strip.tex0, strip.tex1, strip.clamp, strip.alpha, state);
        r.m_material->bind(r.m_shader, strip.surface, input, strip.uv_motion, reads.scene);
        r.prepare_colour_reads();
        set_fog(strip.fogged, strip.fog, strip.fog_colour);
        {
            const profiling::Zone trace("Effects material draw");
            r.m_material->draw_mesh(r.m_shader, mesh);
        }
        state.stats.draw_calls += mesh.draws;
        state.stats.triangles += mesh.vertices / 3;
        glBindVertexArray(r.m_vao);
        glBindBuffer(GL_ARRAY_BUFFER, r.m_vbo);
    }

    // Adds a native strip's `count` vertices with its own state, not the list's words.
    void add_native_strip(const EffectStrip& strip, GLsizei count) {
        // A native strip's state is its material's; it takes nothing from the list.
        if (strip.untextured && r.m_untextured_shader.id() == 0) {
            at += count;
            return;
        }

        Shader& native_shader = strip.untextured ? r.m_untextured_shader : r.m_shader;

        // A shader change finishes the strips gathered so far first.
        if (r.m_active_shader != &native_shader) {
            switch_shader(native_shader);
            ++strip_switches;
        }

        DrawState native_state{};

        native_state.native = true;
        native_state.material = strip.state;
        native_state.image = native_image_of(strip.untextured, strip.image);
        native_state.untextured = strip.untextured;
        native_state.z_write = strip.state.depth_write;
        native_state.fogged = strip.fogged;
        native_state.fog = strip.fog;
        native_state.fog_colour = strip.fog_colour;
        native_state.z_masked = !strip.state.depth_write;
        add(native_state, at, count, !strip.untextured);
        at += count;
    }

    // Adds a strip's `count` vertices with the state its list's words give.
    void add_listed_strip(const EffectStrip& strip, GLsizei count) {
        DrawState wanted{
            strip.tex0,
            strip.tex1,
            strip.clamp,
            r.m_part == EffectPart::Opaque && strip.blend_disabled ? 0 : strip.alpha,
            0,
            0,
            strip.surface,
            strip.uv_motion,
            strip.fogged,
            strip.fog,
            strip.fog_colour,
            0,
            false,
            strip.before_mobys && !before_mobys_writes_z(strip)
        };
        wanted.frame_copy = strip.frame_copy;
        // A frame-copy strip without the pass's snapshot is left out, not drawn from the chip's
        // copy or a placeholder (the black boxes under the dropship's thrusters).
        add(wanted, at, count, strip.frame_copy);
        at += count;
    }

    // Draws or gathers one accepted strip, after the uploads it carries.
    void draw_strip(const EffectStrip& strip) {
        // An image put in the pool may replace what an earlier strip of the draw samples: that
        // one is drawn first, and the state is set again after.
        if (strip.uploads >= 0 && strip.upload_count > 0) {
            upload_strip_textures(strip);
        }

        const auto mesh = prepared.meshes[strip_index];
        const auto count = prepared.strip_counts[strip_index++];
        // A culled resident mesh or fully clipped strip has no geometry. Its uploads above
        // still run in authored order; no shader or material state is needed for an empty draw.
        if (mesh ? mesh->draws == 0 : count == 0) {
            return;
        }
        const std::set<std::uint32_t>& only = strip_only_blocks();

        // A debugging filter: a strip of another texture is skipped (its vertices still count).
        if (!only.empty() && !only.contains(static_cast<std::uint32_t>(strip.tex0 & 0x3FFF))) {
            at += mesh ? 0 : count;
            return;
        }

        const bool plain_strip = !mesh && strip.surface == 0 && !strip.uv_motion.enabled
                                 && r.m_quad_shader.id() && r.m_material->plain_strips_supported()
                                 && render_opt::enabled(render_opt::Opt::EffectStripShader);
        auto& wanted_shader = plain_strip ? r.m_quad_shader : r.m_shader;

        // Shader changes flush the current batch before switching uniforms.
        if (r.m_active_shader != &wanted_shader) {
            switch_shader(wanted_shader);
            ++strip_switches;
        }

        plain_strips += plain_strip ? 1u : 0u;

        // Keep the original strip order and texture uploads around each material draw.
        if (mesh) {
            draw_material_strip(strip, *mesh);
            return;
        }

        // A native strip is drawn with its own state, not the list's words.
        if (strip.native) {
            add_native_strip(strip, count);
            return;
        }

        add_listed_strip(strip, count);
    }

    // Draws the strips, timed on the GPU, in their authored order.
    void draw_strips() {
        std::optional<stats::Scope> strip_timing;

        // Empty strip lists need no GPU timer.
        if (!prepared.strip_counts.empty()) {
            strip_timing.emplace("Effect strips", stats::kGpu, std::source_location::current());
        }

        // Accepted strips retain authored draw and texture-upload order.
        for (const EffectStrip& strip : input.strips) {
            // A strip under three vertices, past the vertex list or not for this part is skipped.
            if (strip.count < 3
                || static_cast<std::size_t>(strip.first) + strip.count > input.strip_vertices.size()
                || !r.draws(strip, input)) {
                continue;
            }

            draw_strip(strip);
        }

        flush();
        strip_timing.reset();
        stats::gauge("effect plain strips", plain_strips);
        stats::gauge("effect strip shader switches", strip_switches);
    }

    // Sends every quad's texture before any quad is drawn. A texture's upload rides on the first
    // quad that names it (frontend::particle_quads hands out the pool keys per frame, in pool
    // order), but the quads are drawn back to front, so a quad drawn before that one would sample
    // what the key held last frame. Only the last upload at each block is sent: an earlier one at
    // the same block is replaced before anything samples it, and the last ones keep their order.
    void upload_quad_textures() {
        const bool quads = prepared.quads;
        std::vector<std::size_t> quad_uploads;

        // The opaque and sky parts draw only quads that upload nothing: the rest sends them all.
        const bool uploads = quads && r.m_part != EffectPart::Opaque && r.m_part != EffectPart::Sky;

        // Gather each quad's CLUT and pixel uploads, in list order.
        for (const EffectQuad& q : uploads ? input.effects : std::span<const EffectQuad>{}) {
            // A complete texture/palette pair must exist before either is uploaded.
            if (q.uploads >= 0
                && static_cast<std::size_t>(q.uploads) + 1 < input.effect_uploads.size()) {
                quad_uploads.push_back(static_cast<std::size_t>(q.uploads));
                quad_uploads.push_back(static_cast<std::size_t>(q.uploads) + 1);
            }
        }

        std::vector<bool> superseded(quad_uploads.size());
        std::unordered_set<std::uint32_t> later_blocks;

        // Walking back, an upload is superseded when a later one goes to the same block.
        for (std::size_t i = quad_uploads.size(); i-- > 0;) {
            superseded[i] = !later_blocks.insert(input.effect_uploads[quad_uploads[i]].dbp).second;
        }

        // Send the uploads that are not superseded, in list order.
        for (std::size_t i = 0; i < quad_uploads.size(); ++i) {
            // An upload a later one replaces is not sent.
            if (!superseded[i]) {
                upload(input.effect_uploads[quad_uploads[i]]);
            }
        }
    }

    // Starts the quads: their GPU timing and shader, their uploads, the near cut and the stream.
    void begin_quads() {
        const bool quads = prepared.quads;

        // Only nonempty quad lists contribute a timed GPU section.
        if (quads) {
            quad_timing.emplace("Effect quads", stats::kGpu, std::source_location::current());
        }

        const bool plain =
            quads && r.m_quad_shader.id() && render_opt::enabled(render_opt::Opt::EffectQuadShader);

        // Quad specialization selects the same source-zero material behavior.
        if (plain || (quads && r.m_active_shader != &r.m_shader)) {
            r.use_shader(plain ? r.m_quad_shader : r.m_shader, view_projection, input.camera.view);
        }

        stats::gauge("effect quad shader", quads && r.m_active_shader == &r.m_quad_shader ? 1 : 0);
        upload_quad_textures();
        // Quads are cut at the near plane, as the game's quad clipper cuts.
        r.m_quads_near_cut = true;
        glUniform1i(r.m_near_cut, 1);

        set.reset();
        quad_indices = quads && r.m_quad_indices != 0;

        // With indices, the quad stream starts at its own first vertex.
        if (quad_indices) {
            r.bind_vertex_stream(r.m_quad_vao, prepared.quads_from);
        }

        at = quad_indices ? 0 : static_cast<GLint>(prepared.quads_from);
        quad_shader = r.m_active_shader;
    }

    // The vertices (or indices) quad `q` takes: six for each of its pieces (append_quads).
    GLsizei quad_count(const EffectQuad& q) const {
        const auto i = static_cast<std::size_t>(&q - input.effects.data());

        return 6 * static_cast<GLsizei>(r.m_quad_pieces[i]);
    }

    // Adds a native quad with its material's state, by the shader its alpha test needs.
    void add_native_quad(const EffectQuad& q) {
        DrawState wanted{};

        wanted.native = true;
        wanted.material = q.state;
        wanted.image = native_image(q);
        wanted.untextured = q.untextured;
        wanted.z_write = q.state.depth_write;
        Shader* shader = q.untextured ? &r.m_untextured_shader : quad_shader;
        const Compare compare = q.state.alpha_test.compare;

        // Only a test that keeps some pixels needs the shader that keeps the test.
        if (!q.untextured && compare != Compare::Always && compare != Compare::Never
            && r.m_test_shader.id()) {
            shader = &r.m_test_shader;
            ++tested_quads;
        }

        // A shader change finishes the quads drawn so far first.
        if (r.m_active_shader != shader) {
            switch_shader(*shader);
        }

        const GLsizei count = quad_count(q);

        add(wanted, at, count, !q.untextured);
        at += count;
    }

    // The shader a listed quad draws with, putting its list's TEST and ZBUF in `wanted` when the
    // quad has them.
    Shader* listed_quad_shader(const EffectQuad& q, DrawState& wanted) {
        // Captured list registers override quad alpha testing and depth writes.
        if (q.registers && r.m_part != EffectPart::Opaque) {
            // The list's TEST and ZBUF (EffectQuad::test, zbuf). An alpha test needs the shader
            // that keeps it; without that shader the quad is drawn as before, every pixel, no Z.
            const gs::Test t = gs::Test::decode(q.test);

            const bool testing =
                t.ate && t.atst != gs::AlphaTest::Always && t.atst != gs::AlphaTest::Never;

            // Missing optional test shaders retain the original untested path.
            if (!testing || r.m_test_shader.id()) {
                wanted.test = q.test;
                wanted.z_write = !gs::Zbuf::decode(q.zbuf).zmsk;

                // Only nontrivial alpha tests need the dedicated tested variant.
                if (testing) {
                    ++tested_quads;
                    return &r.m_test_shader;
                }
            }
        }

        return q.untextured ? &r.m_untextured_shader : quad_shader;
    }

    // Adds a quad with the state its list's words give, or its pair run's.
    void add_listed_quad(const EffectQuad& q) {
        DrawState wanted{q.tex0, q.tex1, q.clamp, q.alpha, q.tbp, q.cbp, 0};

        wanted.untextured = q.untextured;
        wanted.frame_copy = q.frame_copy;

        // A quad of a pair run: the run's state, whichever of its two textures it samples.
        if (const std::size_t i = static_cast<std::size_t>(&q - input.effects.data());
            !prepared.quad_pairs.empty() && prepared.quad_pairs[i].second != 0) {
            const QuadPair& pair = prepared.quad_pairs[i];

            wanted.tex0 = pair.tex0;
            wanted.tbp = pair.first;
            wanted.pair = pair.second;
            paired_quads += q.tbp == pair.second;
        }

        // With indices, batches key only on the controls the draw reads, so more quads share one.
        if (quad_indices) {
            normalize_quad_state(wanted.tex1, wanted.clamp, wanted.alpha);
        }

        Shader* shader = listed_quad_shader(q, wanted);

        // List TEST changes must finish the preceding quad batch first.
        if (r.m_active_shader != shader) {
            switch_shader(*shader);
        }

        // Count why the batch splits, for the stats gauges.
        if (batch.count > 0 && set) {
            texture_splits +=
                wanted.tex0 != set->tex0 || wanted.tbp != set->tbp || wanted.cbp != set->cbp;
            sampler_splits += wanted.tex1 != set->tex1 || wanted.clamp != set->clamp;
            blend_splits += wanted.alpha != set->alpha;
        }

        const GLsizei count = quad_count(q);

        add(wanted, at, count, !q.untextured);
        at += count;
    }

    // Draws the quads in their captured order, which keeps back-to-front blending across shader
    // switches.
    void draw_quads() {
        // Each quad this part draws, in the captured order.
        for (const EffectQuad& q : prepared.quads ? input.effects : std::span<const EffectQuad>{}) {
            // A quad that is not for this part or with no sample is skipped.
            const auto index = static_cast<std::size_t>(&q - input.effects.data());
            if (!r.draws(q, input)
                || (!prepared.quad_visible.empty() && !prepared.quad_visible[index])) {
                continue;
            }

            // An untextured quad without its shader cannot be drawn.
            if (q.untextured && r.m_untextured_shader.id() == 0) {
                continue;
            }

            // A native quad's state is its material's; it takes nothing from the list.
            if (q.native) {
                add_native_quad(q);
                continue;
            }

            add_listed_quad(q);
        }

        flush();
    }

    // Declares the texture a listed quad samples, once for each TEX0 and blocks in `sources`.
    void declare_listed_quad(
        const EffectQuad& quad,
        std::vector<RasterTexture>& textures,
        std::set<std::tuple<std::uint64_t, std::uint32_t, std::uint32_t>>& sources
    ) {
        // A quad not drawn, untextured or with a texture already declared adds nothing.
        if (!r.draws(quad, input) || quad.untextured
            || !sources.emplace(quad.tex0, quad.tbp, quad.cbp).second) {
            return;
        }

        // A panel the 2D renderer drew is its own texture.
        if (const unsigned panel = r.offscreen_texture(quad.tex0, quad.tbp)) {
            textures.push_back({panel});
            return;
        }

        auto tex0 = gs::Tex0::decode(quad.tex0);

        // A quad's own pool key replaces the TEX0 blocks.
        if (quad.tbp != 0) {
            tex0.tbp0 = quad.tbp;
            tex0.cbp = quad.cbp;
        }

        // The quad draw takes the same TEXA interpretation as the ordinary batch path.
        const auto handle = state.textures.resolve(tex0, {0, false, 0x80});

        const auto [texture, mips] = state.textures.prepare_draw_texture(handle);
        textures.push_back({texture, mips});
    }

    // The textures the quads will sample, each once, by name.
    std::vector<RasterTexture> quad_textures() {
        std::vector<RasterTexture> textures;
        std::set<std::tuple<std::uint64_t, std::uint32_t, std::uint32_t>> sources;

        // Declare each texture the quads will sample, once each.
        for (const EffectQuad& quad : input.effects) {
            // A native quad's image is declared by its own texture, not by its zero words.
            if (quad.native) {
                // Only a drawn quad with an image has a texture to declare.
                if (const TextureHandle handle = r.draws(quad, input) ? native_image(quad) : 0) {
                    const auto [texture, mips] = state.textures.prepare_draw_texture(handle);
                    textures.push_back({texture, mips});
                }

                continue;
            }

            // A frame-copy quad samples the pass's native snapshot, declared as a texture read.
            if (quad.frame_copy) {
                // Only a drawn quad, and only when the pass has a snapshot.
                if (reads.frame_copy != 0 && r.draws(quad, input)) {
                    textures.push_back({reads.frame_copy});
                }

                continue;
            }

            declare_listed_quad(quad, textures, sources);
        }

        std::ranges::sort(textures, {}, &RasterTexture::name);
        const auto distinct = std::ranges::unique(textures, {}, &RasterTexture::name);

        textures.erase(distinct.begin(), distinct.end());

        return textures;
    }

    // Draws the quads, in a raster pass of their own that declares every texture they sample
    // where the pass can know them all now.
    void record_quads() {
        // Quad uploads are finished, so the texture set stays stable through every blend and TEST
        // batch.
        if (prepared.quads_from < r.m_vertices.size() && !r.m_material
            && !enhanced_rendering_available() && !texture_pack::dumping()) {
            const std::vector<RasterTexture> textures = quad_textures();

            const RasterBuffer geometry[]{
                {r.m_vbo, r.m_vertices.size() * sizeof(Vertex)},
                {r.m_quad_indices, r.m_quad_capacity * 6 * sizeof(std::uint32_t)}
            };
            // A newly prepared image can leave a different sampler binding than the strip batch
            // did.
            r.m_applied = AppliedState{};
            quads_declared = true;
            raster_pass(
                "effect quads",
                reads.target,
                {std::span(geometry).first(quad_indices ? 2 : 1),
                 textures,
                 ColourAttachments::ColourDepth},
                [this] { draw_quads(); }
            );
        } else {
            draw_quads();
        }
    }

    // Ends the pass: the pair unit emptied, the depth comparison, the gauges, the material's pass
    // and what begin turned on.
    void finish() {
        r.m_quads_near_cut = false;

        // Leave the pair unit empty for the next renderer.
        if (pair_bound) {
            unbind_pair();
        }

        // A native quad may have changed the comparison: the next renderer finds the pass's.
        r.set_depth_function(GL_GEQUAL);
        stats::gauge("effect quads alpha tested", tested_quads);
        stats::gauge("effect quads on a pair's second texture", paired_quads);

        // The batch split counts are only reported on Vulkan.
        if (prepared.quads && gl::is_vulkan()) {
            stats::gauge("effect quad texture splits", texture_splits);
            stats::gauge("effect quad sampler splits", sampler_splits);
            stats::gauge("effect quad blend splits", blend_splits);
        }

        stats::gauge("effects uploads reused", double(reused_uploads));

        // The material publishes counters after its final draw.
        if (r.m_material) {
            r.m_material->finish_pass();
        }

        stats::gauge("effects upload bytes reused", double(reused_bytes));
        glBindVertexArray(0);
        glDisable(GL_BLEND);
        glDepthMask(GL_TRUE);

        // Turn off what this pass turned on.
        if (cut) {
            glDisable(GL_CLIP_DISTANCE0);
        }

        // The same for the depth clamp.
        if (clamp) {
            glDisable(GL_DEPTH_CLAMP);
        }
    }
};

void EffectRenderer::draw_prepared(
    const FrameInput& input,
    RenderState& state,
    const PreparedEffects& prepared,
    const EffectDrawInputs& reads,
    bool has_colour_pass
) {
    m_texture_filter = input.texture_filter;

    DrawPass pass(*this, input, state, prepared, reads);

    pass.has_colour_pass = has_colour_pass;
    pass.begin();
    pass.draw_strips();
    pass.begin_quads();
    pass.record_quads();
    pass.finish();
}

void EffectRenderer::bind_pair_texture(RenderState& state, const DrawState& wanted) {
    gs::Tex0 tex0 = gs::Tex0::decode(wanted.tex0);

    tex0.tbp0 = wanted.pair;
    tex0.cbp = wanted.cbp;
    const TextureHandle texture = state.textures.resolve(tex0, {0, false, 0x80});
    const auto wrap = gs::Clamp::decode(wanted.clamp);
    const gs::Tex1 tex1 = gs::Tex1::decode(wanted.tex1);
    const bool linear_min = tex1.mmin == 1 || tex1.mmin == 4 || tex1.mmin == 5;

    // As apply sets the first texture: the wrap by the pool, the filter here.
    glActiveTexture(GL_TEXTURE0 + kPairUnit);
    state.textures
        .bind_wrapped(texture, wrap.wms == gs::Wrap::Repeat, wrap.wmt == gs::Wrap::Repeat);
    glTexParameteri(
        GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(tex1.mmag ? GL_LINEAR : GL_NEAREST)
    );
    glTexParameteri(
        GL_TEXTURE_2D,
        GL_TEXTURE_MIN_FILTER,
        static_cast<GLint>(linear_min ? GL_LINEAR : GL_NEAREST)
    );
    glActiveTexture(GL_TEXTURE0);
}

}  // namespace openrac::renderer
