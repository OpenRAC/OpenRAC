// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The direct renderer: the GIF packets the game builds for its 2D path (HUD,
// text, fades, letterbox, the screen clears) turned into GPU draw calls, after
// OpenGOAL's DirectRenderer (OPENGOAL_NOTES.md, sections 4.4 and 5.1).
//
// Two halves:
//
//   - GifInterpreter, on the CPU: reads GIF tags (PACKED, REGLIST, IMAGE)
//     and A+D register writes, keeps the drawing registers' values, assembles
//     each primitive's vertices into triangles, and groups them into draws
//     that share one GPU state. Image transfers go to the texture pool. It
//     makes no GL calls, so it is tested on its own.
//   - DirectRenderer, the bucket renderer: runs the interpreter over its
//     bucket's packets and issues one draw call per group, with the state
//     translated to GL (blend equation, depth test, alpha test in the shader,
//     scissor, texture).
//
// This is a translation of register state to draw calls. It rasterises
// nothing itself and keeps no image of the chip's memory: textures come from
// the pool, frame buffer and depth buffer are the GPU's.
//
// Conventions, from the chip and OpenGOAL's shaders: colours are in the
// chip's units (0x80 is 1.0 when modulating), the alpha test compares the
// chip's alpha, depth is reversed (bigger is nearer; cleared to 0), and a
// failed alpha test that still writes colour or depth is drawn twice
// (the "double draw").

#pragma once

#include <array>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "renderer/direct/draw_state.h"
#include "renderer/direct/gs.h"
#include "renderer/effects/screen_effect.h"
#include "renderer/frame/frame_record.h"
#include "renderer/gl/shader.h"
#include "renderer/renderer.h"
#include "renderer/textures/texture_pool.h"

namespace openrac::renderer {

// The chip blends Cv = (A - B) * C + D, A, B, D each one of Cs, Cd, 0 and C
// one of As, Ad, FIX (0x80 = 1.0). Expanded, the colour is a multiple of Cs
// plus a multiple of Cd, each multiple k * C + m with k in {-1, 0, 1} and m
// in {0, 1}; GL's factors and equation express every such pair whose sign
// works out, which covers every mode the games use.
//
// GL clamps the source alpha and the constant to 1, while the chip's As and FIX reach 0xFF (about
// 2.0): Oltanis's ice adds its layers with As up to 0xFF. Where C weighs Cs alone (D the colour
// added to or taken from, Cd not weighed: Cs C + Cd, Cd - Cs C, Cs C), the shader multiplies Cs by
// C itself (source_scale) and GL takes it as it is; the chip's sum clamps at 255 either way, so the
// source clamped first gives the same colour.
//
// Cd (C + 1) (A Cd, B 0, D Cd: Maktar's arena curtain brightens the frame under it with 0x49) is
// beyond GL's factors too: the shader writes the weight C as the colour and GL adds Cd * that
// colour (DST_COLOR) to Cd (ONE). GL clamps the written weight at 1, so C above 0x80 brightens at
// most 2x.
// What the shader multiplies the source colour by before GL blends it.
enum class SourceScale : int {
    None = 0,         // nothing
    Alpha = 1,        // the source's alpha, As
    Fix = 2,          // FIX / 128 (GlBlend::fix)
    WeightAlpha = 3,  // the colour written is As itself, for DST_COLOR
    WeightFix = 4,    // the colour written is FIX itself, for DST_COLOR
    Over = 5,         // (Cs - Cd) As + Cd: Cs As a hair low, so GL's rounding cuts as the chip
};

// A blend as GL draws it: its factors and equation, and what the shader does to the source first.
struct GlBlend {
    unsigned src = 0x0001;                         // Source factor; GL_ONE by default.
    unsigned dst = 0;                              // Destination factor; GL_ZERO by default.
    unsigned equation = 0x8006;                    // Equation; GL_FUNC_ADD by default.
    float constant = 0.0f;                         // GL's constant alpha, at most 1.
    SourceScale source_scale = SourceScale::None;  // What the shader scales the source by.
    float fix = 0.0f;                              // FIX / 128, unclamped, for SourceScale::Fix.
    bool exact = true;                             // False when GL only comes close.
};

// Returns the GL blend that draws `blend`; `exact` says whether GL matches it or comes close.
GlBlend translate_blend(const Blend& blend);
// The game's GS blend (ALPHA's A, B, C, D and FIX) as native coefficients: the GIF interpreter's
// and the effect records' translation (P4 moves the records to native blends, P8 retires it).
Blend blend_from_gs(const gs::Alpha& alpha);

// The same for the game's ALPHA register.
inline GlBlend translate_blend(const gs::Alpha& alpha) {
    return translate_blend(blend_from_gs(alpha));
}

// The game's TEST register's alpha and depth tests as native ones (the GIF interpreter's edge).
AlphaTest alpha_test_from_gs(const gs::Test& test);
// The depth half of the same.
DepthTest depth_test_from_gs(const gs::Test& test);

// What a GifInterpreter knows of the game's screen.
struct DirectConfig {
    // The game's frame buffer: 512 x 448 for PAL Ratchet & Clank.
    int screen_width = 512;
    // Its height in lines.
    int screen_height = 448;
    // The game's display buffer (a block address; its draw buffer is g_draw_buffer_block). Any
    // other target is drawn off screen, to be sampled later, however wide it is (the save page
    // draws its 512 x 128 hint panel at 0x1E00, right after the draw buffer).
    std::uint32_t display_block = 0x0000;
};

// One vertex as the GPU gets it (32 bytes).
struct DirectVertex {
    float x, y, z;         // normalised device coordinates; z from the chip's depth
    float s, t, q;         // texture coordinates times q (divided per pixel)
    std::uint8_t rgba[4];  // the chip's colour, 0x80 = 1.0
    float fog;             // 1: no fog, 0: all fog colour
};

static_assert(sizeof(DirectVertex) == 32);

// The GPU state of a draw: everything a register write can change that the
// draw call depends on. Two draws with equal states are merged.
struct DirectState {
    bool textured = false;                              // Samples a texture.
    TextureHandle texture = 0;                          // The pool's texture it samples.
    bool texture_full_alpha = false;                    // The texture's alpha runs to 0xFF.
    bool tcc = false;                                   // Alpha comes from the texture.
    TextureCombine combine = TextureCombine::Modulate;  // How texel and colour combine.
    bool linear_mag = false;                            // Magnifies linearly.
    bool linear_min = false;                            // Minifies linearly.
    bool clamp_s = false;                               // Clamps across, else repeats.
    bool clamp_t = false;                               // Clamps down, else repeats.
    Blend blend{};                                      // The blend.
    AlphaTest alpha_test{};                             // The alpha test.
    DepthTest depth{};                                  // The depth test.
    bool depth_write = true;                            // Writes depth.
    std::uint8_t colour_writes = kWriteColour;          // The kWrite* bits it writes.
    PixelRect scissor{};                                // The scissor, in the target's pixels.
    bool fog = false;                                   // Fogged.
    std::uint32_t fog_colour = 0;                       // The fog colour, FOGCOL's RGB.
    // Textured from a frame buffer, or from a copy of part of one (the game's blur, bands and
    // washes): the texture is the render target as drawn so far.
    bool frame_source = false;
    // Textured from the frame snapshot (FrameSnapshot): pixels the game read back from its frame
    // buffer and sends back into it.
    bool snapshot = false;
    // Drawn into an off-screen target (the GS block of a FRAME narrower than the screen: the menu's
    // panels), or textured from one; 0 for the main frame / a texture of the pool.
    std::uint32_t target = 0;
    // The off-screen target it samples, 0 for none.
    std::uint32_t source = 0;
    // A glyph of the 2D layer's text drawn natively: the texture is the font's distance field
    // (TexturePool::distance_field), its alpha the distance to the glyphs' edge.
    bool distance_field = false;
    // A picture the game's data gives, drawn larger than it is: cubic scaling instead of bilinear.
    bool sharp_scale = false;
    TextureHandle field = 0;  // its distance field, beside the texture itself
    // Over a font a texture pack replaced (0 none, 1 a drop shadow, 2 the text): the picture's
    // alpha is its maker's, soft to the edge, and the text's soft edge let the shadow behind it
    // show through as black strokes over the letters. The text's edge is made crisp (2) from the
    // sampled alpha; the shadow keeps its own soft edge (1). A big page's field would be 16 times
    // its texels.
    int sharpen_alpha = 0;
    // The whole target's on a target wider than the picture, as a fade is (kWholeMarker).
    bool whole = false;
    // Cut at the picture's sides even with the HUD at the target's sides (kPictureMarker).
    bool picture = false;
    // Placed as the picture's (its shape, in the target's middle) but not cut at the picture's
    // sides on a wider target (kUnclippedMarker): what the television's edge cut off is drawn
    // there.
    bool unclipped = false;
    // Textured from the frame recorder's snapshot `id` (openrac_frame_snapshot), 0 for none.
    std::uint32_t snapshot_picture = 0;
    // Textured from a split-screen view's picture (FrameInput::view_pictures, a GL texture), 0 for
    // none.
    unsigned view_picture = 0;

    bool operator==(const DirectState&) const = default;
};

// One draw: a state and the run of vertices drawn with it, or a vertexless step.
struct DirectDraw {
    DirectState state;        // its state
    std::uint32_t first = 0;  // first vertex
    std::uint32_t count = 0;  // vertices (three per triangle)
    // Not 0: no vertices, the mobys a moby marker names, drawn into state.target here
    // (FrameInput::target_mobys), about the target's centre (its XYOFFSET's 2048), in its pixels.
    std::uint64_t mobys = 0;
    // The mobys' centre in the target's pixels.
    float centre_x = 0.0f, centre_y = 0.0f;
    // The first mobys since the target was last drawn into otherwise (a new panel): its depth is
    // cleared first. Mobys drawn one after another (Ratchet, then the Clank on his back) share it.
    bool clear_depth = false;
    // Not 0: no vertices, the target as drawn so far kept as the recorder's snapshot `snapshot`
    // (openrac_frame_snapshot).
    std::uint32_t snapshot = 0;
    // Not None: no vertices, a native post pass over the target as drawn so far
    // (openrac_frame_screen_effect, renderer/effects/screen_effect.h).
    ScreenEffect screen{};

    // Drawn with no vertices of its own: mobys, a snapshot or a screen effect.
    [[nodiscard]] bool vertexless() const {
        return mobys != 0 || snapshot != 0 || screen.kind != ScreenEffectKind::None;
    }

    // Has something to draw.
    [[nodiscard]] bool draws() const { return count != 0 || vertexless(); }
};

// Draw diagnostics belong to the graphics owner; render jobs capture the producer's setting.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): a per-thread setting, set by its owner
inline thread_local bool g_dump_draws = false;

// An off-screen target covers this many chip pixels across and down (the largest the games' panels
// use), drawn at kOffscreenScale to kOffscreenMaxScale times that resolution: as many screen pixels
// as the frame gives a chip row, so a vendor or pause panel is as sharp as the HUD beside it.
inline constexpr int kOffscreenPixels = 512;
inline constexpr int kOffscreenScale = 2;     // the least scale
inline constexpr int kOffscreenMaxScale = 4;  // the most scale

// The off-screen targets the 2D path has drawn (DirectRenderer), by GS block, with the GL texture
// each is drawn in: a world quad that samples one (the cockpit screen's picture, Going Commando's
// level 0 closing scene) is drawn from that texture (renderer/effects/effects.cpp), as the chip
// reads the block. The texture covers kOffscreenPixels chip pixels across and down, first row on
// top. Set at the end of each 2D pass, so a quad drawn before it in a frame sees the last frame's
// picture.
struct OffscreenTexture {
    std::uint32_t block = 0;  // The GS block the target is at.
    unsigned texture = 0;     // The GL texture it is drawn in.
};

// The targets of the last 2D pass.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): shared with the frontend
inline std::vector<OffscreenTexture> g_offscreen_textures;
// Whether world quads sample them (GameProfile::own_mobys_into_narrow_buffers: Going Commando);
// off, a world quad reads the block from the texture pool as before.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): shared with the frontend
inline bool g_quads_sample_targets = false;

// The game reading its frame buffer back (sceGsExecStoreImage: the pause and vendor menus keep the
// frame they open over, and send it back into the frame each frame as image transfers). The port
// answers the read with the frame it drew, scaled to the chip's pixels (frame_pixel says where each
// pixel of a transfer is), and keeps that frame at full resolution here: a transfer back into the
// draw buffer whose pixels are ones it answered with is drawn from this texture instead.
struct FrameSnapshot {
    unsigned texture = 0;                 // GL, the frame as drawn (first row at the bottom)
    int width = 0, height = 0;            // its size
    std::vector<std::uint64_t> answered;  // hash_bytes() of each block of pixels handed back
    // The port picture id it is drawn as (openrac_frame_snapshot_world), 0 for none.
    std::uint32_t picture = 0;
};

// The frame kept for the game's read-back.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): shared with the frontend
inline FrameSnapshot g_frame_snapshot;

// The draw buffer the games draw the frame in, read back and write into: 8 x 64 pixels wide, right
// after the display buffer. Where it is and how tall follow the display the game sets
// (set_draw_buffer_block): PAL Ratchet & Clank's 512-line display puts it at block 0x1000, 448
// lines tall; the 448-line display of its 60 Hz mode (and of the NTSC games) at 0xE00, 416 lines.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): shared with the frontend
inline std::uint32_t g_draw_buffer_block = 0x1000;
// The draw buffer's height in lines.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): shared with the frontend
inline int g_draw_buffer_lines = 448;
// The draw buffer's width, in 64-pixel units.
inline constexpr std::uint32_t kDrawBufferWidth = 8;

// Sets where the draw buffer starts and how many lines it has.
inline void set_draw_buffer_block(std::uint32_t block, int lines) {
    g_draw_buffer_block = block;
    g_draw_buffer_lines = lines;
}

// Where pixel (x, y) of a PSMCT32 rectangle at block `base`, `width` 64-pixel units wide, is in the
// draw buffer: through the chip's 64 x 32 pixel pages (the same pages whichever buffer width the
// transfer gives). False if the base is not on a page of the draw buffer.
bool frame_pixel(std::uint32_t base, std::uint32_t width, int x, int y, int& frame_x, int& frame_y);

// Reads the game's GIF packets into draws (the file comment says how). Owns its draws and
// vertices; the texture pool it uploads to outlives it.
class GifInterpreter {
public:
    // Makes an interpreter that uploads into `textures`.
    explicit GifInterpreter(TexturePool& textures, DirectConfig config = {});

    // The off-screen targets drawn to and not since overwritten by a transfer (their GS block).
    const std::vector<std::uint32_t>& offscreen_blocks() const { return m_offscreen; }

    // The GS blocks recorded panels (TargetBegin) were drawn through, with the panel's id.
    const std::vector<std::pair<std::uint32_t, std::uint32_t>>& panel_aliases() const {
        return m_panel_alias;
    }

    // The off-screen targets drawn to since the last call, but those a transfer has since started
    // at (their GS block), and none from then on: what the world's effect quads drawn in between
    // may have sampled, even when a later transfer took the target back as texture memory.
    std::vector<std::uint32_t> take_drawn_blocks() { return std::exchange(m_drawn, {}); }

    // A GIF packet: tags and their data, as the game sends to the chip
    // (PATH3, or DIRECT through VIF1). Returns false if it is malformed;
    // error() says where. An unfinished payload continues in the next call;
    // draws accumulate until clear().
    bool gif(std::span<const std::uint8_t> input);

    // The 2D layer's quads drawn natively: a marker in the 2D path (an A+D write to the NOP
    // register, kUiQuadMarker in the value's top 16 bits, the index in its low 24 bits; bits 24-29
    // name the tick that recorded it, which the frontend reads) draws quads[index] there, in the
    // context the packets before it set up.
    void set_ui_quads(std::span<const UiQuad> quads) { m_ui_quads = quads; }

    // The frame recorder's commands (docs/port/FRAME_RECORDER.md) drawn where they go in the 2D
    // stream fed next: each splice's offset is in the whole 2D path, `base` the offset of the
    // stream's first byte in it. Those not reached by the stream's end run at finish_commands().
    void set_commands(
        const FrameRecording* recording, std::span<const FrameSplice> splices, std::size_t base
    ) {
        m_recording = recording;
        m_splices = splices;
        m_splice_base = base;
        m_next_splice = 0;
    }

    // Runs the commands the stream did not reach and ends the recording's place.
    void finish_commands();
    // One recorded command, drawn now (after what the stream drew so far).
    void run_command(const FrameCommand& command);

    // Split screen: the views' pictures (FrameInput::view_pictures), each drawn at its view's first
    // World command of the commands run next.
    void set_view_pictures(const std::array<unsigned, kFrameViews>& pictures) {
        m_view_pictures = pictures;
        m_views_drawn = 0;
    }

    // Whether the moby markers drawn into the main frame become draws (FrameInput::screen_mobys).
    void set_screen_mobys(bool on) { m_screen_mobys = on; }

    // Whether what comes is the part of a split frame after its world (DirectBackground drew the
    // part before it): a full-screen fill there goes over the finished world (a fade at full
    // strength), not under it, so it is drawn rather than taken for the frame's clear.
    void set_over_world(bool on) { m_over_world = on; }

    // Whether the frame starts from the last picture shown (FrameInput::over_last_picture): then
    // the renderer clears nothing, and a full-screen fill that replaces the frame is drawn.
    void set_over_last_picture(bool on) { m_over_last_picture = on; }

    // The top 16 bits of a native quad's marker (set_ui_quads).
    static constexpr std::uint64_t kUiQuadMarker = 0x4E55;

    // The target the frame is drawn into (RenderTarget): the picture's width as a part of it, and
    // whether a scissor of the screen's whole width is cut at the target's sides instead
    // (wide_2d). Says which of the chip's pixel columns a draw in the frame can reach
    // (covers_no_pixel).
    void set_picture(float picture_scale_x, bool wide_2d) {
        m_picture_scale_x = picture_scale_x;
        m_wide_2d = wide_2d;
    }

    // Mobys the game drew while rendering to a texture: a marker of the same form, kMobyMarker in
    // the top 16 bits, the mobys' count in bits 32-47 and the first's address in the low 32,
    // becomes a draw of no vertices (DirectDraw::mobys) in the target being drawn.
    static constexpr std::uint64_t kMobyMarker = 0x4D42;
    // Where the world is drawn: a marker of the same form, kWorldMarker in the top 16 bits, put by
    // the game's terrain pass (rac1/host/render_native.c). The frontend splits the 2D path there
    // (FrameInput::direct_before_world); drawing passes over it.
    static constexpr std::uint64_t kWorldMarker = 0x574C;
    // The frame the game read back, whole and at the frame's resolution, over everything so far: a
    // marker of the same form, kFrameMarker in the top 16 bits, for a game whose own transfer back
    // is not in its list (Going Commando's tiles, rac2/host/picture.c).
    static constexpr std::uint64_t kFrameMarker = 0x4653;
    // Going Commando's HUD is one tree of widgets, without Ratchet & Clank's anchored slots:
    // between two markers of the same form, kHudSideMarker in the top 16 bits, what lies left or
    // right of the middle goes out that far (the low 32 bits, the chip's pixels; 0 ends it), with
    // "HUD: Edges". With kHudStretch set too, an element across the middle and past it on both
    // sides (a frame round the screen) is stretched instead: its parts past the middle go out as
    // the rest does.
    static constexpr std::uint64_t kHudSideMarker = 0x4853;
    // The bit of a kHudSideMarker that stretches a frame round the screen.
    static constexpr std::uint64_t kHudStretch = 1ull << 32;
    // With kHudSplit instead, what is between the two markers parts at a line of its own (bits 34
    // to 45, in the chip's pixels): left of it goes left and right of it right, each side as one
    // block whose outer edge goes to the picture's edge (no further in than a small margin). Two
    // panels the game draws side by side across the middle, which meet off it (Tabora's driving
    // HUD: its health bar and its distance meter meet at 283 of 512), go apart whole.
    static constexpr std::uint64_t kHudSplit = 1ull << 33;
    // What fills the sides of a target wider than the picture (a still picture's backdrop): from a
    // marker of the same form, kWholeMarker in the top 16 bits and 1 in the low bit, to one with 0
    // there, the draws stretch to the whole target, as a fade does, instead of keeping their shape
    // in its middle. On a target of the picture's own shape it changes nothing.
    static constexpr std::uint64_t kWholeMarker = 0x5754;
    // From a marker of the same form, kPictureMarker in the top 16 bits and 1 in the low bit, to
    // one with 0 there, a scissor of the screen's whole width stays the picture's even with "HUD:
    // Edges" (RenderTarget::wide_2d). A menu parks its hidden panels past the screen's sides; this
    // keeps them out of sight, as on the television.
    static constexpr std::uint64_t kPictureMarker = 0x5043;
    // From a marker of the same form, kUnclippedMarker in the top 16 bits and 1 in the low bit, to
    // one with 0 there, the draws keep their place and shape in the middle of a target wider than
    // the picture but are not cut at the picture's sides (DirectState::unclipped): what the game
    // drew past the screen's edge (a glow larger than the screen) shows at the target's sides.
    static constexpr std::uint64_t kUnclippedMarker = 0x5543;

    // A VIF1 stream carrying GIF data in DIRECT and DIRECTHL commands, with
    // the bookkeeping codes around them (NOP, FLUSH, STCYCL...). A command
    // that starts a VU program (MSCAL, UNPACK, MPG) is not the direct path:
    // the call returns false.
    bool vif(std::span<const std::uint8_t> stream);

    // One register write, as an A+D pair carries it.
    void write_register(std::uint8_t address, std::uint64_t value);

    // Forget this frame's vertices and draws; the registers keep their values.
    void clear();

    // After clear(): the draws (with their vertices) the next part of the frame starts with, drawn
    // as if it had read them first (DirectRenderer::flush's held-back off-screen draws).
    void carry(std::vector<DirectDraw> draws, std::vector<DirectVertex> vertices);

    // Returns this frame's vertices so far.
    const std::vector<DirectVertex>& vertices() const { return m_vertices; }

    // Returns this frame's draws so far.
    const std::vector<DirectDraw>& draws() const { return m_draws; }

    // Returns what the last failed call found wrong.
    const std::string& error() const { return m_error; }

private:
    // A vertex as the chip holds it between the kick and the primitive.
    struct GsVertex {
        std::uint32_t x = 0, y = 0;                       // 12.4 fixed point, before XYOFFSET
        std::uint32_t z = 0;                              // depth
        std::uint8_t fog = 0xFF;                          // fog: 0xFF none, 0 all fog colour
        std::uint8_t rgba[4] = {0x80, 0x80, 0x80, 0x80};  // colour, 0x80 = 1.0
        float s = 0.0f, t = 0.0f, q = 1.0f;               // STQ texture coordinates
        std::uint32_t u = 0, v = 0;                       // 12.4 texel coordinates (PRIM.FST)
    };

    // The registers that come in two copies, one per drawing context.
    struct Context {
        gs::Tex0 tex0{};                 // TEX0_n.
        gs::Tex1 tex1{};                 // TEX1_n.
        gs::Clamp clamp{};               // CLAMP_n.
        gs::Xyoffset xyoffset{};         // XYOFFSET_n.
        gs::Scissor scissor{};           // SCISSOR_n.
        gs::Alpha alpha{0, 1, 0, 1, 0};  // ALPHA_n.
        gs::Test test{};                 // TEST_n.
        gs::Frame frame{};               // FRAME_n.
        gs::Zbuf zbuf{};                 // ZBUF_n.
    };

    // Writes PRIM, which starts a new primitive.
    void write_prim(std::uint64_t value);
    // Queues the current vertex, and draws the primitive once it has its vertices; with `draw`
    // false (XYZ3, XYZF3) the vertex is only queued.
    void kick(bool draw);
    // Draws one of the 2D layer's quads (set_ui_quads) through the registers, as the packets would.
    void native_quad(const UiQuad& quad);
    // A UiItem of the recording: its own state, no register.
    void native_item(const UiItem& item, std::span<const UiImage> images);
    // A fill, clear or picture of the recording, over `command`'s rectangle.
    void native_rect(const FrameCommand& command, const DirectState& state, float depth);
    // A split-screen view's picture over its rectangle, at its World command (set_view_pictures).
    void view_world(const FrameView& view);
    // A draw of the mobys `value` names (count << 32 | list) in the target being drawn, as the
    // moby markers make.
    void moby_draw(std::uint64_t value);
    // Runs the splices at or before byte `at` of the stream fed now.
    void run_splices(std::size_t at);
    const FrameRecording* m_recording = nullptr;  // set_commands; not owned
    std::span<const FrameSplice> m_splices{};     // set_commands
    std::size_t m_splice_base = 0;                // set_commands' `base`
    std::size_t m_next_splice = 0;                // the first splice not run yet
    // The recorder's own panel and scissor (TargetBegin, Scissor), 0 / unset for none.
    std::uint32_t m_recorded_target = 0;
    // set_view_pictures.
    std::array<unsigned, kFrameViews> m_view_pictures{};
    std::uint32_t m_views_drawn = 0;  // Bits of the views whose picture was drawn.
    // The recorder's panel's centre, in its pixels.
    std::array<float, 2> m_recorded_centre{256.0f, 224.0f};
    // The recorder's scissor is set.
    bool m_recorded_scissor_set = false;
    // The recorder's scissor.
    PixelRect m_recorded_scissor{};
    // set_ui_quads; not owned.
    std::span<const UiQuad> m_ui_quads{};
    bool m_screen_mobys = false;       // set_screen_mobys
    bool m_over_world = false;         // set_over_world
    bool m_over_last_picture = false;  // set_over_last_picture
    bool m_glyph = false;              // native_quad: drawing a glyph
    bool m_shadow = false;             // native_quad: drawing a glyph's drop shadow (kUiShadow)
    bool m_in_native = false;          // native_quad: its own vertices
    // Draws a triangle, flat shaded with `colour_from`'s colour unless PRIM's IIP is set.
    void emit_triangle(
        const GsVertex& a, const GsVertex& b, const GsVertex& c, const GsVertex& colour_from
    );
    // Whether a primitive whose corners are these covers no pixel of the chip: no pixel's sample
    // point (its integer coordinates) inside the corners' box, on either axis, within the scissor.
    // The chip then draws nothing; scaled up, GL would still fill the window pixels between two
    // samples that the box overlaps (a sprite slid to just past the screen's last column).
    bool covers_no_pixel(std::initializer_list<const GsVertex*> corners) const;
    // Whether a textured primitive's texels stay within one copy of its texture, each way
    // (note_texel_span): a repeating texture it does not repeat is sampled clamped.
    void note_texel_span(std::initializer_list<const GsVertex*> corners);
    float m_picture_scale_x = 1.0f;  // set_picture
    bool m_wide_2d = false;          // set_picture
    // Draws a sprite between two corners, or skips it when the frame already holds it.
    void emit_sprite(const GsVertex& a, const GsVertex& b);
    // Draws a line as a quad one pixel wide.
    void emit_line(const GsVertex& a, const GsVertex& b);
    // Draws a point as a quad one pixel square.
    void emit_point(const GsVertex& a);
    // Draws a quad of corners 0 1 / 2 3 as two triangles, in the current draw.
    void emit_quad(const DirectVertex corners[4]);
    // Adds vertices to the last draw, scaled by its texture's uv_scale.
    void append_vertices(std::span<const DirectVertex> vertices);

    // The last flat sprites, as the games draw a bevelled text frame from seven of them (rac1's
    // DrawUIFrame): when the newest seven are such a frame, they are drawn as one rectangle with
    // round corners instead of stairs.
    struct FlatSprite {
        GsVertex a, b;                   // its corners
        std::size_t begin = 0, end = 0;  // its vertices in m_vertices
    };

    // Notes a strip of two flat triangles that is a rectangle; `last` is its fourth vertex.
    void note_strip_rect(const GsVertex& last);
    // Draws the newest seven rectangles as one with round corners when they are a frame.
    void round_ui_frame(const GsVertex& last);
    std::vector<FlatSprite> m_flat_sprites;  // the last seven at most
    GsVertex m_strip_first;                  // the current strip's first vertex
    std::size_t m_strip_begin = 0;           // the current strip's first vertex in m_vertices
    int m_strip_triangles = 0;               // triangles in the current strip
    // An image transfer into the draw buffer: its pixels drawn where the chip would store them.
    void draw_frame_upload(const ImageUpload& upload);
    // The frame snapshot over the whole target (kFrameMarker).
    void draw_frame_snapshot();
    // What was drawn since the last marker out to its side, and the next stretch's width.
    void hud_side(int side, bool stretch, int split);
    int m_hud_side = 0;                  // how far out the open side goes, 0 for none
    bool m_hud_stretch = false;          // kHudStretch was set
    int m_hud_split = -1;                // the split line in the chip's pixels, -1 for none
    std::uint32_t m_hud_side_first = 0;  // the first vertex since the side opened
    // The HUD's placement as item data (UiItem::side, ::place): the items of one placement, their
    // first vertices, moved out together when it ends (place_items).
    void place_items();
    std::uint32_t m_place = 0;                 // the open placement, 0 for none
    float m_place_move = 0.0f;                 // how far out it goes, in clip space
    std::vector<std::uint32_t> m_place_first;  // its items' first vertices
    bool m_whole = false;                      // between kWholeMarker's two markers
    bool m_picture = false;                    // between kPictureMarker's two markers
    bool m_unclipped = false;                  // between kUnclippedMarker's two markers
    // Returns the GPU's vertex for a chip vertex.
    DirectVertex convert(const GsVertex& v) const;
    // Sets `x`, `y` to the vertex's place in the picture's pixels.
    void screen_position(const GsVertex& v, float& x, float& y) const;
    // Resolves the current sampling and draw state before grouping this primitive with earlier
    // draws.
    void ensure_draw();
    // Returns the primitive's attributes: PRIM's, or PRMODE's when PRMODECONT.AC is 0.
    const gs::Prim& attributes() const;
    // Returns the drawing context the attributes pick.
    const Context& context() const;
    // Adds IMAGE data to the transfer open, and hands it to the pool once whole.
    void image_data(std::span<const std::uint8_t> data);
    // Keeps `message` as the error and returns false.
    bool fail(std::string message);

    TexturePool& m_textures;  // the pool uploads go to; not owned
    DirectConfig m_config;    // the screen

    // The frame buffers drawn to since the last clear, as texture base pointers (blocks): a
    // primitive textured from one of them reads back what was drawn (a full-screen blur, a
    // copy). Without render-to-texture those are left out rather than drawn with a wrong texture.
    std::vector<std::uint32_t> m_targets;

    // Frame buffers ever drawn to (block, width in 64 pixels), and copies the game made of parts
    // of them inside the chip: a texel (u, v) at `dbp` is the frame's pixel (u + x, v + y).
    struct FrameBuffer {
        std::uint32_t block, width;  // its block, and its width in 64-pixel units
    };

    // A copy of part of the frame inside the chip.
    struct FrameCopy {
        std::uint32_t dbp;  // where the copy went
        int x, y;           // where its texel (0, 0) is in the frame
    };

    std::vector<FrameBuffer> m_frame_buffers;  // the frame buffers, each once
    std::vector<FrameCopy> m_frame_copies;     // the copies not overwritten since
    // Off-screen targets ever drawn to (their GS block): a FRAME narrower than the screen, which
    // the game renders a panel into and then draws as a texture.
    std::vector<std::uint32_t> m_offscreen;
    // Recorded panels the game's packets drew through a GS block: block, panel id.
    std::vector<std::pair<std::uint32_t, std::uint32_t>> m_panel_alias;
    // Those drawn to since take_drawn_blocks(), less those a transfer has since started at.
    std::vector<std::uint32_t> m_drawn;
    // What each block's texture was last drawn as, for the log: a texture that stops being drawn
    // from the pool is what a 2D layer that flickers or goes shows.
    enum class TextureKind : std::uint8_t {
        Texture,
        Missing,
        Offscreen,
        Frame
    };
    // What each block's texture was last drawn as.
    std::unordered_map<std::uint32_t, TextureKind> m_texture_kind;
    // Notes what the texture at `tbp` is drawn as, and logs a change.
    void note_texture_kind(std::uint32_t tbp, std::uint8_t psm, TextureKind kind);
    // Keeps the bytes of `packet` from `from` on for the next call (a tag whose data runs on).
    bool carry_tag(std::span<const std::uint8_t> packet, std::size_t from);
    // A tag at `from` of `packet` whose data runs past its end: carried into the next call (image
    // data of an open transfer, or anything outside a VIF DIRECT), else dropped. Returns true.
    bool cut_tag(const gs::GifTag& tag, std::span<const std::uint8_t> packet, std::size_t from);
    // Reads a PACKED tag's data: PRE's PRIM, then NLOOP loops of its NREG registers.
    void read_packed(const gs::GifTag& tag, std::span<const std::uint8_t> data);
    // Writes one PACKED quadword (`lo`, `hi`) as its descriptor says.
    void packed_register(std::uint32_t descriptor, std::uint64_t lo, std::uint64_t hi);
    // Reads a REGLIST tag's data: each 64-bit word to the register its place names.
    void read_reglist(const gs::GifTag& tag, std::span<const std::uint8_t> data);
    // Reads the GIF data of a DIRECT or DIRECTHL at `at` of `stream` (the code at `code_at`,
    // `immediate` quadwords) and moves `at` past it. Returns false if the stream is broken.
    bool vif_direct(
        std::span<const std::uint8_t> stream,
        std::size_t& at,
        std::size_t code_at,
        std::uint32_t immediate
    );
    // Logs a register that places draws and transfers, with draw dumping on.
    void log_register(std::uint8_t address, std::uint64_t value) const;
    // Writes a vertex register, PRIM or a NOP marker. Returns false for any other register.
    bool write_vertex_register(std::uint8_t address, std::uint64_t value);
    // Acts on a NOP marker of the port (kUiQuadMarker and the others).
    void write_marker(std::uint64_t value);
    // Writes a register of an image transfer. Returns false for any other register.
    bool write_transfer_register(std::uint8_t address, std::uint64_t value);
    // Writes a register of the drawing state. Returns false for one nothing depends on.
    bool write_state_register(std::uint8_t address, std::uint64_t value);
    // Writes a register of a drawing context into `c`, by its context 1 address. Returns false for
    // an address that is no context register.
    bool write_context_register(Context& c, std::uint8_t address, std::uint64_t value);
    // Writes TEX2 into `c`: TEX0's format and CLUT fields.
    void write_tex2(Context& c, std::uint64_t value);
    // Writes FRAME into `c`, noting a frame buffer on screen once.
    void write_frame(Context& c, std::uint64_t value);
    // TRXDIR: opens an upload from the host (0) or makes a copy inside the chip (2).
    void start_transfer(std::uint32_t direction);
    // Opens an upload of the rectangle BITBLTBUF, TRXPOS and TRXREG name.
    void open_upload();
    // A copy inside the chip: out of the frame, kept as where the texture is in the frame.
    void copy_in_chip();
    // Returns the state of a frame upload's draw: from the snapshot or from its own texture.
    DirectState frame_upload_state(const ImageUpload& upload, bool snapshot);
    // Adds a frame upload's quads, one per run of a page row, to the last draw.
    void append_frame_runs(const ImageUpload& upload, bool snapshot);
    // Writes a native quad's CLAMP_1, TEX0_1 and PRIM as its packet would.
    void write_native_prim(const UiQuad& quad, bool sprite);
    // Returns the target a moby marker draws into (0 for the screen); `aliased` says whether it is
    // a recorded panel found by its block.
    std::uint32_t moby_target(bool& aliased) const;
    // Adds a draw of the mobys `value` names into the off-screen `target`.
    void moby_draw_into(std::uint32_t target, std::uint64_t value, bool aliased);
    // FrameOp::Fill: a flat rectangle, with a depth of its own or none.
    void run_fill(const FrameCommand& c);
    // FrameOp::Clear: the target's colour, depth or both.
    void run_clear(const FrameCommand& c);
    // FrameOp::Picture: an image of the recording, or the snapshot's picture, over a rectangle.
    void run_picture(const FrameCommand& c);
    // FrameOp::Snapshot: a draw that keeps the target as drawn so far as picture `id`.
    void push_snapshot(std::uint32_t id);
    // FrameOp::ScreenEffect: a draw of the effect over the target as drawn so far.
    void push_screen_effect(const FrameCommand& c);
    // FrameOp::TargetBegin: draws go into the recorded panel from here.
    void begin_recorded_target(const FrameCommand& c);
    // FrameOp::Scissor: what follows is cut to the command's rectangle, or not cut.
    void set_recorded_scissor(const FrameCommand& c);
    // Returns the target a UiItem goes to: the recorded panel, context 1's off-screen FRAME, or 0.
    std::uint32_t item_target() const;
    // Returns a UiItem's draw state, with `image` its image (null when flat).
    DirectState item_state(const UiItem& item, const UiImage* image, std::uint32_t target);
    // Returns a UiItem's scissor: its clip (inside the recorder's), the recorder's, or the target.
    PixelRect item_scissor(const UiItem& item, std::uint32_t target) const;
    // Adds a UiItem's two triangles to the last draw, noting it for its HUD placement.
    void append_item(const UiItem& item, const UiImage* image, std::uint32_t target);
    // Sets a UiItem's four corners, in clip space.
    void item_corners(
        const UiItem& item, const UiImage* image, std::uint32_t target, DirectVertex (&corners)[4]
    ) const;
    // Logs a sprite with its state, with draw dumping on.
    void log_sprite(const GsVertex& a, const GsVertex& b) const;
    // Returns whether a sprite from `a` to `b` is the game's clear of the frame, not drawn.
    bool is_frame_clear(const GsVertex& a, const GsVertex& b) const;
    // Returns whether a sprite is a copy of the draw buffer the picture already is.
    bool is_frame_copy(const GsVertex& a, const GsVertex& b) const;
    // Moves a plain fill's corners `p`, `q` on to the screen's edge they reach.
    void fill_to_edge(const GsVertex& a, const GsVertex& b, DirectVertex& p, DirectVertex& q) const;
    // Returns whether the seven rectangles of `run` are a bevelled frame of `box` (x0, y0, x1, y1
    // in 12.4) drawn as `last`.
    static bool is_ui_frame(
        const FlatSprite* run, const std::array<std::int64_t, 4>& box, const GsVertex& last
    );
    // Logs a vertex of a residual draw once per place, with OPENRAC_UI_RESIDUAL set.
    void log_residual_vertex() const;
    // Logs a primitive with its state, with draw dumping on.
    void log_primitive() const;
    // Draws or queues a point, line, line strip or sprite vertex.
    void kick_line_kind(bool draw);
    // Draws or queues a triangle, strip or fan vertex.
    void kick_triangle_kind(bool draw);
    // Draws a strip's triangle, noting where the strip starts and whether it is a rectangle.
    void draw_strip_triangle();
    // Sets a vertex's texture coordinates in `out`; `offscreen` says the draw goes off-screen.
    void texel_coordinates(const GsVertex& v, bool offscreen, DirectVertex& out) const;
    // Returns a vertex's texel place: U and V in pixels of the texture.
    std::array<float, 2> texel_position(const GsVertex& v) const;
    // Returns the state the next draw takes from the registers.
    DirectState draw_state();
    // Points a GS block a recorded panel draws through at the panel.
    void alias_recorded_panel();
    // Sets a textured draw's texture and how it is sampled.
    void texture_sampling(DirectState& s);
    // A missing texture writes nothing (unless asked to show), and the texture's kind is noted.
    void unwritten_missing_texture(DirectState& s);
    // Returns what a textured draw's texture turned out to be.
    TextureKind texture_kind(const DirectState& s) const;
    // Returns the scissor in the target's pixels; `offscreen` keeps the buffer's own.
    PixelRect draw_scissor(bool offscreen) const;
    // Returns the points around a frame of `box` with round corners, each as `last` but placed.
    static std::vector<GsVertex> frame_ring(
        const std::array<std::int64_t, 4>& box, const GsVertex& last
    );
    // Sets the state of a draw of the frame's own pixels: decal, clamped, no depth written, over
    // the whole screen.
    void frame_copy_state(DirectState& s) const;
    // A TEX0 or TEX2 write's CLUT load (CLD), into the pool's copy of the chip's CLUT buffer.
    void clut_load(const gs::Tex0& t);
    std::uint32_t m_cbp0 = 0xFFFFFFFFu;  // the chip's CBP0 and CBP1, for CLD 4 and 5
    std::uint32_t m_cbp1 = 0xFFFFFFFFu;
    // The off-screen target the current context draws into (its block), or 0.
    std::uint32_t offscreen_target() const;
    // The target a texture at block `tbp` is: a block drawn off-screen, or a recorded panel aliased
    // to it; 0 for neither.
    std::uint32_t sampled_target(std::uint32_t tbp) const;
    bool is_offscreen(const gs::Frame& f) const;  // a target that is not one of the frame buffers
    // Whether a texture at `tbp` is a frame buffer or a copy of one; if so, where its texel (0, 0)
    // is in the frame.
    bool frame_source(std::uint32_t tbp, int& x, int& y) const;
    // A transfer has put a rectangle of `height` lines from line `y` at `dbp`: the off-screen
    // targets and frame copies in the memory it covers are gone.
    void overwritten(
        std::uint32_t dbp,
        std::uint32_t dbw,
        std::uint8_t psm,
        std::uint32_t y,
        std::uint32_t height
    );

    Context m_context[2];               // the two drawing contexts
    gs::Prim m_prim{};                  // PRIM
    gs::Prim m_prmode{};                // PRMODE
    bool m_use_prim_attributes = true;  // PRMODECONT.AC
    gs::Texa m_texa{0, false, 0x80};    // TEXA
    std::uint32_t m_fog_colour = 0;     // FOGCOL
    GsVertex m_current;                 // the vertex registers (RGBAQ, ST, UV, FOG)
    float m_packed_q = 1.0f;            // Q from a PACKED ST, taken by the next RGBAQ

    GsVertex m_queue[3];  // the vertices queued for the primitive
    int m_queued = 0;     // how many are queued

    // An image transfer in progress.
    gs::Bitbltbuf m_bitbltbuf{};     // BITBLTBUF
    gs::Trxpos m_trxpos{};           // TRXPOS
    gs::Trxreg m_trxreg{};           // TRXREG
    ImageUpload m_upload;            // the transfer's bytes so far
    std::size_t m_upload_bytes = 0;  // expected; 0 when no transfer is open

    // A register the draw state depends on was written since the state was last worked out.
    bool m_state_dirty = true;
    // The primitive being drawn reaches no texel past its texture's edges, along s and along t
    // (note_texel_span): a REPEAT wrap is drawn as a clamp then.
    bool m_within_s = false;
    bool m_within_t = false;
    DirectState m_state;                   // the state of the draw being added to
    std::vector<DirectVertex> m_vertices;  // this frame's vertices
    std::vector<DirectDraw> m_draws;       // this frame's draws
    std::string m_error;                   // error()
    // A GIF tag and the part of its data that has come so far, finished by the next packet.
    std::vector<std::uint8_t> m_gif_pending;
    // Reading one VIF DIRECT's data (vif()): a register tag it cuts off is dropped, not carried.
    bool m_in_direct = false;
};

// The bucket renderer of the direct path: runs a GifInterpreter over its bucket's packets and
// draws its draws with GL. Owns the interpreter and its GL objects.
class DirectRenderer : public BucketRenderer {
public:
    // The packets in a bucket are GIF data, or a VIF1 stream carrying it.
    enum class Input {
        Gif,
        Vif
    };

    // Makes a renderer of `bucket` whose packets are `input`; init() makes its GL side.
    DirectRenderer(
        std::string name, Bucket bucket, DirectConfig config = {}, Input input = Input::Gif
    );
    ~DirectRenderer() override;

    bool init(RenderState& state, std::string& error) override;
    void render(const FrameInput& input, RenderState& state) override;
    void prepare(const FrameInput& input, RenderState& state) override;
    bool reads_frame_depth() const override;
    bool draws_nothing() const override;
    void release() override;

    // As a component of another renderer: feed packets, then flush() draws
    // what was fed.
    bool submit(std::span<const std::uint8_t> packets);
    // Retains a skipped frame's texture uploads and register state, without drawing its geometry.
    // Requires exclusive graphics ownership, just like submit().
    bool retain_uploads(std::span<const std::uint8_t> packets);
    // `background`: the part of the frame before the world (DirectBackground), drawn without
    // depth writes, since the world it is under is drawn after it.
    void flush(RenderState& state, bool background = false);

    // Returns the interpreter; valid after init().
    GifInterpreter& interpreter() { return *m_interpreter; }

    // The frame being drawn, for its moby markers (FrameInput::target_mobys).
    void set_frame_input(const FrameInput* input) { m_frame = input; }

    // The part before the world was drawn this frame (DirectBackground): the next render() draws
    // the part over it.
    void set_world_split() { m_world_split = true; }

private:
    // Every vertex of the draw nearer than any world surface, so a test against the world's depth
    // passes everywhere (kNearestWorldDepth in direct.cpp).
    bool nearer_than_world(const DirectDraw& d) const;
    const FrameInput* m_frame = nullptr;  // set_frame_input; not owned
    bool m_world_split = false;           // set_world_split, for the next render()
    bool m_prepared = false;  // prepare() read this frame's packets; render() only draws
    bool m_nothing = false;   // prepare() found nothing to draw
    // Sets the GS draw state and returns the two sampled texture names.
    std::array<unsigned, 2> apply(const DirectState& state, RenderState& render_state);
    // Draws one draw, or runs its vertexless step.
    void draw(const DirectDraw& draw, RenderState& render_state);
    bool m_background = false;  // flush(): the part before the world
    // flush(): no draw has changed the frame's depth yet, so it holds only the world's.
    bool m_world_depth = true;
    // flush(), on a target wider than the picture: the triangles being drawn are the whole
    // target's (what covered the whole screen), not the picture's in its middle.
    bool m_whole_target = true;

    DirectConfig m_config;                          // the screen
    Input m_input;                                  // what the bucket's packets are
    std::unique_ptr<GifInterpreter> m_interpreter;  // made by init()
    // The 2D shader as it drops a pixel failing the alpha test: discarded, or on a multisampled
    // frame its samples masked out (OPENRAC_SAMPLE_MASK), except on Apple's systems. use_program
    // picks one.
    Shader m_shader;
    // The program that masks samples out.
    Shader m_shader_masked;
    // The masked program is in use.
    bool m_masked = false;
    // Makes the masked or the plain program current, with its uniforms.
    void use_program(bool masked);
    // Looks up the uniforms of both programs.
    void look_up_uniforms();
    // Makes the vertex array and buffer, with DirectVertex's attributes.
    void make_vertex_array();
    // Makes one sampler for each mix of linear magnify, linear minify, clamp S and clamp T.
    void make_samplers();
    // Sets the viewport and the pixel offset for a draw's target.
    void set_viewport(const DirectState& s, const RenderState& render_state);
    // Binds a textured draw's texture (unit 0) and distance field (unit 1) and sets how they are
    // read. Returns the two textures bound.
    std::array<unsigned, 2> bind_sampled(const DirectState& s, RenderState& render_state);
    // Returns the texture a textured draw samples.
    unsigned sampled_texture(const DirectState& s, RenderState& render_state);
    // Returns the texture of kept picture `id`: the recorder's, the snapshot's, or the placeholder.
    unsigned picture_texture(std::uint32_t id, const RenderState& render_state) const;
    // Copies what the frame holds now into the frame copy's texture, and returns it.
    unsigned copy_frame(const RenderState& render_state);
    // Binds the placeholder on the units a draw does not read, noting it in `textures`.
    void bind_placeholders(
        const DirectState& s, RenderState& render_state, std::array<unsigned, 2>& textures
    );
    // Sets GL's blending from a draw's blend.
    void set_blend(const Blend& blend);
    // Sets the scissor, from the chip's pixels to the target's.
    void set_scissor(const DirectState& s, const RenderState& render_state);
    // Returns where a draw into `target` goes: its off-screen square, or the frame.
    RenderTarget draw_target(std::uint32_t target, const RenderState& render_state);
    // Draws a screen effect over the target as drawn so far, then takes this renderer's state again.
    void draw_screen_effect(const DirectDraw& d, RenderState& render_state);
    // Hands a draw's mobys to the frontend, then takes this renderer's state again.
    void draw_mobys(const DirectDraw& d, const RenderState& render_state);
    // Draws a draw's triangles, in one or two passes as its alpha test needs.
    void draw_triangles(const DirectDraw& d, RenderState& render_state);

    // A run of triangles of a draw (flush): its part of the game's picture, in the target's
    // middle, or of the whole target.
    struct DrawRun {
        const DirectDraw* draw;  // The draw the run is part of.
        std::uint32_t first;     // The run's first vertex.
        std::uint32_t count;     // The run's vertices.
        bool whole;              // Of the whole target, not the picture.
    };

    // Moves the plain fills of `draws` out to the edges of `target` in `placed`, and on a target
    // wider than the picture, narrows the picture's triangles into its middle. Returns the runs
    // to draw on a wide target (none on another).
    static std::vector<DrawRun> place_vertices(
        std::span<const DirectDraw> draws,
        const std::vector<std::uint32_t>& hold_targets,
        std::vector<DirectVertex>& placed,
        const RenderTarget& target
    );
    // Sorts the triangles of `d` on a wide `target` into `runs`, placing them in `placed`.
    static void place_wide_draw(
        const DirectDraw& d,
        std::vector<DirectVertex>& placed,
        const RenderTarget& target,
        std::vector<DrawRun>& runs
    );
    // Draws each run as its part of its draw, with its own scissor.
    void draw_runs(const std::vector<DrawRun>& runs, RenderState& state);
    // Leaves GL as the next renderer expects it.
    void restore_gl(const RenderState& state);
    // Clears the interpreter, carrying the draws held back to the part after the world.
    void carry_held(const std::vector<std::uint32_t>& hold_targets);
    // Uploads the vertices, placed on the target (place_vertices). Returns the runs to draw on a
    // wide target.
    std::vector<DrawRun> upload_vertices(
        const std::vector<std::uint32_t>& hold_targets, const RenderTarget& target
    );
    // The vertex array.
    unsigned m_vao = 0;
    // The vertex buffer.
    unsigned m_vbo = 0;
    // The render target as drawn so far, copied for a draw that reads the frame (frame_source).
    unsigned m_frame_copy = 0;
    int m_frame_copy_width = 0;   // its width
    int m_frame_copy_height = 0;  // its height

    // The off-screen targets' GL side, by GS block: a square of kOffscreenPixels chip pixels.
    struct Offscreen {
        unsigned framebuffer = 0;  // the framebuffer
        unsigned texture = 0;      // its colour texture
        unsigned depth = 0;        // its depth renderbuffer
    };

    // Each target made, by GS block.
    std::vector<std::pair<std::uint32_t, Offscreen>> m_offscreen_targets;
    // The targets' side in texels (kOffscreenPixels times the scale fit_offscreen chose).
    int m_offscreen_side = kOffscreenPixels * kOffscreenScale;
    // Returns the target of `block`, made on first use.
    const Offscreen& offscreen(std::uint32_t block);
    // Sizes the targets for a frame `frame_height` pixels high; a new size drops the old targets.
    void fit_offscreen(int frame_height);
    // Frees every target's GL objects.
    void release_offscreen();
    // Puts the targets drawn to in g_offscreen_textures.
    void publish_offscreen();

    // The frame recorder's snapshots (openrac_frame_snapshot), by id: GL textures of the target's
    // size, first row at the bottom.
    struct Picture {
        unsigned texture = 0;       // the GL texture
        int width = 0, height = 0;  // its size
    };

    // Each snapshot kept, by id.
    std::unordered_map<std::uint32_t, Picture> m_pictures;
    // Copies the target as drawn so far into snapshot `id`.
    void keep_snapshot(std::uint32_t id, const RenderTarget& target);
    // The recorder's screen effects (openrac_frame_screen_effect), drawn where they come.
    ScreenEffects m_screen_effects;
    std::vector<DirectVertex> m_placed;     // staging buffer reused across frames
    std::size_t m_vbo_bytes = 0;            // the vertex buffer's size
    std::string m_last_error;               // the last error logged, logged once
    std::array<unsigned, 16> m_samplers{};  // one per filter and clamp mix (init)
    unsigned m_bound_sampler = 0xFFFFFFFF;  // the sampler on unit 0, all ones for unknown

    // Last-uploaded state for the active 2D shader program to skip redundant driver calls.
    struct DrawCache {
        unsigned framebuffer = 0xFFFFFFFFu;
        int viewport_w = -1;
        int viewport_h = -1;
        int textured = -1;
        int sharpen_alpha = -1;
        int fog_enable = -1;
        std::uint32_t fog_colour = 0xFFFFFFFFu;
        int tcc = -1;
        int tfx = -1;
        float tex_alpha_scale = -1.0f;
        int distance_field = -1;
        int sharp_scale = -1;
        int tex_t1 = -1;
        int source_scale = -1;
        float source_fix = -1.0f;
    } m_draw_cache{};

    // The uniform locations of one program.
    struct Uniforms {
        int textured, tcc, tfx, tex_alpha_scale, fog_enable, fog_colour, alpha_test, alpha_ref,
            alpha_keep_failing, distance_field, sharp_scale, sharpen_alpha, tex_t1, pixel_offset,
            source_scale, source_fix;
    } m_uniforms{};  // those of the program in use

    // The plain program's uniforms, then the masked one's.
    std::array<Uniforms, 2> m_program_uniforms{};
};

// The part of a DirectRenderer's frame that comes before the world (FrameInput::
// direct_before_world), drawn by that renderer when this one's turn comes: added ahead of the world
// renderers, the DirectRenderer itself after them. Its registers carry on from one part to the
// next.
class DirectBackground : public BucketRenderer {
public:
    // Makes the part before the world of `direct`, which outlives it.
    explicit DirectBackground(DirectRenderer& direct)
        : BucketRenderer(direct.name() + " (before the world)", direct.bucket()),
          m_direct(direct) {}

    void render(const FrameInput& input, RenderState& state) override {
        // Only a frame with commands or recorded splices before the world draws anything here; the
        // registers are flushed and the split is marked so the rest of the frame carries on from
        // them.
        if (!input.direct_before_world.empty() || input.splices_before_world != 0) {
            m_direct.interpreter().set_ui_quads(input.ui_quads);
            m_direct.interpreter().set_screen_mobys(static_cast<bool>(input.screen_mobys));
            m_direct.interpreter().set_over_world(false);
            m_direct.interpreter().set_over_last_picture(input.over_last_picture);
            m_direct.set_frame_input(&input);
            m_direct.interpreter().set_view_pictures(input.view_pictures);
            m_direct.interpreter()
                .set_commands(input.recording, input.splices.first(input.splices_before_world), 0);
            m_direct.submit(input.direct_before_world);
            m_direct.interpreter().finish_commands();
            m_direct.flush(state, true);
            m_direct.set_world_split();
        }
    }

private:
    DirectRenderer& m_direct;  // the renderer whose part this is; not owned
};

}  // namespace openrac::renderer
