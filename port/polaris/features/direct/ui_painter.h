// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The 2D layer on the CPU: runs the frame recorder's commands (docs/port/FRAME_RECORDER.md) into
// triangles, grouped into draws that share one GPU state. Images go to the texture pool. It draws
// nothing itself (DirectRenderer does), so it is tested on its own.
//
// Colours are in the game's units (0x80 is 1.0 when modulating) and depth is reversed (bigger is
// nearer, cleared to 0).

#pragma once

#include <array>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <unordered_set>
#include <utility>
#include <vector>

#include "polaris/assets/textures/texture_pool.h"
#include "polaris/core/frame/frame_record.h"
#include "polaris/features/direct/direct_draw.h"
#include "polaris/features/direct/gs.h"
#include "polaris/features/direct/hud_parts.h"

namespace openrac::renderer {

// Turns the 2D layer's recorded commands into draws. Owns its draws and vertices; the texture pool
// it puts images in outlives it.
class UiPainter {
public:
    // An off-screen panel and the place in the game's texture memory its picture is sampled at.
    struct Panel {
        std::uint32_t block;  // The place, in blocks.
        std::uint32_t id;     // The panel's target.
    };

    // Makes a painter that puts images in `textures`, for a game's screen of `config`.
    explicit UiPainter(TexturePool& textures, DirectConfig config = {});

    // Runs the commands `splices` names, in order. A panel left open goes on in the next call.
    void run(const FrameRecording& recording, std::span<const FrameSplice> splices);

    // Puts the images the commands name in the texture pool and draws nothing: a frame that is not
    // shown still keeps what later frames draw with.
    void keep_images(const FrameRecording& recording, std::span<const FrameSplice> splices);

    // Forgets the draws and vertices, for the next part of the frame.
    void clear();

    // Closes a panel left open: a new frame starts.
    void begin_frame();

    // After clear(): the draws (with their vertices) the next part of the frame starts with, as if
    // it had drawn them first (DirectRenderer::flush's held-back panels).
    void carry(std::vector<DirectDraw> draws, std::vector<DirectVertex> vertices);

    // Split screen: the views' pictures (FrameInput::view_pictures), each drawn at its view's first
    // World command of the commands run next.
    void set_view_pictures(const std::array<unsigned, kFrameViews>& pictures) {
        m_view_pictures = pictures;
        m_views_drawn = 0;
    }

    // Whether the mobys drawn into the main frame become draws (FrameInput::screen_mobys).
    void set_screen_mobys(bool on) { m_screen_mobys = on; }

    // Whether what comes is the part of a split frame after its world: a full-screen fill there goes
    // over the finished world (a fade at full strength), so it is drawn, not taken for the frame's
    // clear.
    void set_over_world(bool on) { m_over_world = on; }

    // Whether the frame starts from the last picture shown (FrameInput::over_last_picture): then
    // the renderer clears nothing, and a full-screen fill that replaces the frame is drawn.
    void set_over_last_picture(bool on) { m_over_last_picture = on; }

    // The target the frame is drawn into (RenderTarget): the picture's width as a part of it, and
    // whether a scissor of the screen's whole width is cut at the target's sides instead
    // (wide_2d). Says which pixel columns a draw in the frame can reach (covers_no_pixel).
    void set_picture(float picture_scale_x, bool wide_2d) {
        m_picture_scale_x = picture_scale_x;
        m_wide_2d = wide_2d;
    }

    // The panels that can be sampled now, and those drawn since the last call whose place an image
    // has only partly taken since: the world's quads drawn before that image sampled them.
    std::vector<Panel> take_sampled_panels();

    // Returns the vertices so far.
    const std::vector<DirectVertex>& vertices() const { return m_vertices; }

    // Returns the draws so far.
    const std::vector<DirectDraw>& draws() const { return m_draws; }

private:
    // A corner of a quad as the game computed it.
    struct Corner {
        std::uint32_t x = 0, y = 0;  // 12.4 fixed point, before the quad's origin
        std::uint32_t u = 0, v = 0;  // 12.4 texel coordinates
        std::uint32_t rgba = 0;      // colour, 0x80 = 1.0
    };

    // A quad being drawn: its record, and its texture's name read.
    struct Quad {
        const UiQuad& record;
        gs::Tex0 texture;
        // Its texels stay within one copy of the texture, across and down (note_texel_span): a
        // repeating texture it does not repeat is sampled clamped.
        bool within_s = false, within_t = false;

        // Whether the record has `flag` (kUi*).
        [[nodiscard]] bool has(std::uint32_t flag) const { return (record.flags & flag) != 0; }

        // The size of what it is drawn into, whose middle is at 2048: twice what lies before it.
        [[nodiscard]] float width() const;
        [[nodiscard]] float height() const;
    };

    // A flat rectangle of the last ones drawn, as the games draw a bevelled text frame from seven of
    // them (rac1's DrawUIFrame).
    struct FlatRect {
        Corner a, b;                     // its corners
        std::uint32_t z = 0;             // its depth
        std::size_t begin = 0, end = 0;  // its vertices in m_vertices
    };

    // The box of a bevelled frame, in 12.4: x0, y0, x1, y1.
    using FrameBox = std::array<std::int64_t, 4>;

    // Draws one recorded command, after what is drawn so far.
    void run_command(const FrameRecording& recording, const FrameCommand& command);
    // Puts an image in the texture pool, where the quads after it name it by its place.
    void run_upload(const ImageUpload& image);
    // Fills a rectangle, or clears a target.
    void run_fill(const FrameCommand& command);
    void run_clear(const FrameCommand& command);
    // Draws a picture: an image of the recording, or a snapshot.
    void run_picture(const FrameRecording& recording, const FrameCommand& command);
    // Keeps the target as drawn so far as the snapshot `id`.
    void push_snapshot(std::uint32_t id);
    // A screen effect over the target as drawn so far.
    void push_screen_effect(const FrameRecording& recording, const FrameCommand& command);
    // Opens a panel: what follows goes into it.
    void begin_panel(const FrameCommand& command);
    // The scissor of what follows, or none.
    void set_scissor(const FrameCommand& command);
    // The frame kept for the game's read-back, over the whole target.
    void draw_last_frame();
    // A split-screen view's picture over its rectangle, at its World command.
    void view_world(const FrameView& view);

    // A draw of the mobys `value` names (count << 32 | list), of no vertices.
    void draw_mobys(std::uint64_t value);

    // Ends the HUD side open and opens `side` (FrameOp::HudSide): what was drawn since goes out.
    void hud_side(const HudMove& side);
    // Ends the open placement of items (UiItem::place): they go out together.
    void place_items();

    // Draws a quad of the 2D layer whose texture the game names by its place.
    void paint_quad(const UiQuad& record);
    // The corner `i` of a quad, its rows of texels kept between `top` and `bottom`.
    static Corner corner_of(const UiQuad& record, int i, float top, float bottom);
    // Draws a quad's two triangles, each cut by itself.
    void paint_strip(Quad& quad, const Corner (&corners)[4]);
    // Draws one triangle, in `last`'s colour unless the quad is shaded.
    void paint_triangle(Quad& quad, const Corner& a, const Corner& b, const Corner& last);
    // Draws a rectangle between two corners, or skips it when the frame already holds it.
    void paint_rect(Quad& quad, const Corner& a, const Corner& b);
    // Whether a rectangle is the game's clear of the frame, which the renderer has done.
    [[nodiscard]] bool is_frame_clear(const Quad& quad, const Corner& a, const Corner& b) const;
    // Takes a plain fill that covers the screen's last column or line on to the screen's edge.
    void fill_to_edge(
        const Quad& quad, const Corner& a, const Corner& b, DirectVertex& p, DirectVertex& q
    ) const;
    // Whether no pixel's sample point lies inside the corners' box and the scissor.
    [[nodiscard]] bool covers_no_pixel(
        const Quad& quad, std::initializer_list<const Corner*> corners
    ) const;
    // Sets whether the corners' texels stay within one copy of the texture.
    static void note_texel_span(Quad& quad, std::initializer_list<const Corner*> corners);
    // Returns the GPU's vertex of a corner.
    [[nodiscard]] DirectVertex convert(const Quad& quad, const Corner& corner) const;
    // Starts the quad's draw, or goes on with the last one when their states are equal.
    void ensure_draw(const Quad& quad);
    // Returns the state a quad is drawn with.
    DirectState quad_state(const Quad& quad);
    // Sets what a textured quad samples, and how.
    void set_texture(const Quad& quad, DirectState& state);
    // Returns a quad's scissor in its target's pixels.
    [[nodiscard]] PixelRect quad_scissor(const Quad& quad) const;

    // Notes a strip that is a flat rectangle, for round_ui_frame().
    void note_flat_rect(const Quad& quad, const Corner (&corners)[4], std::size_t begin);
    // Draws the newest seven rectangles as one with round corners when they are a bevelled frame.
    void round_ui_frame(const Quad& quad, const Corner& last);
    static bool is_ui_frame(const FlatRect* run, const FrameBox& box);
    static std::vector<Corner> frame_ring(const FrameBox& box, const Corner& last);

    // Draws a quad from the game's data alone: its image, or a flat colour.
    void paint_item(const UiItem& item, std::span<const UiImage> images);
    DirectState item_state(const UiItem& item, const UiImage* image);
    [[nodiscard]] PixelRect item_scissor(const UiItem& item) const;
    // Cuts an upright item to its own box where the box would not follow it. Returns false when
    // nothing is left of it.
    bool cut_item(const UiItem& item, DirectState& state, DirectVertex (&corners)[4]) const;
    // Returns how the items of `item`'s placement move out.
    [[nodiscard]] static HudItemsMove item_move(const UiItem& item);
    void append_item(const UiItem& item, const DirectVertex (&corners)[4]);
    void item_corners(const UiItem& item, const UiImage* image, DirectVertex (&corners)[4]) const;

    // Draws a fill, a clear or a picture over `command`'s rectangle.
    void paint_area(const FrameCommand& command, const DirectState& state, float depth);

    // Starts a draw of `state`, or goes on with the last one when their states are equal.
    void start_draw(const DirectState& state);
    // Adds four corners (0 1 / 2 3) as two triangles to the last draw.
    void append_quad(const DirectVertex (&corners)[4]);
    // Adds vertices to the last draw, scaled by its texture's uv_scale.
    void append_vertices(std::span<const DirectVertex> vertices);

    // Returns the panel sampled at `block`, 0 for none.
    [[nodiscard]] std::uint32_t sampled_panel(std::uint32_t block) const;
    // Forgets the panels an image put over them has replaced.
    void overwritten(const ImageUpload& image);
    // Returns the whole of what is drawn into now, in its pixels.
    [[nodiscard]] PixelRect whole_target() const;
    // Returns the size of what is drawn into now, in its pixels.
    [[nodiscard]] float target_width() const;
    [[nodiscard]] float target_height() const;

    TexturePool& m_textures;  // the pool images go to; not owned
    DirectConfig m_config;    // the screen

    std::vector<DirectVertex> m_vertices;
    std::vector<DirectDraw> m_draws;

    // The open panel (FrameOp::TargetBegin), 0 for the frame, and its middle in its pixels.
    std::uint32_t m_panel = 0;
    std::array<float, 2> m_panel_centre{};
    // The recorder's scissor (FrameOp::Scissor), none for the whole target.
    std::optional<PixelRect> m_scissor;
    // The panels that can be sampled, each place once.
    std::vector<Panel> m_panels;
    // Those drawn since take_sampled_panels().
    std::vector<Panel> m_drawn;

    std::array<unsigned, kFrameViews> m_view_pictures{};  // set_view_pictures
    std::uint32_t m_views_drawn = 0;   // Bits of the views whose picture was drawn.
    bool m_screen_mobys = false;       // set_screen_mobys
    bool m_over_world = false;         // set_over_world
    bool m_over_last_picture = false;  // set_over_last_picture
    float m_picture_scale_x = 1.0f;    // set_picture
    bool m_wide_2d = false;            // set_picture
    bool m_whole = false;              // FrameOp::Wide is on
    bool m_picture = false;            // FrameOp::PictureBand is on
    bool m_unclipped = false;          // FrameOp::Unclipped is on

    HudMove m_hud_side;                        // the HUD side open
    std::uint32_t m_hud_side_first = 0;        // the first vertex since it opened
    std::uint32_t m_place = 0;                 // the placement open, 0 for none
    HudItemsMove m_place_move{};               // how far out it goes
    std::vector<std::uint32_t> m_place_first;  // its items' first vertices

    std::vector<FlatRect> m_flat_rects;  // the last seven at most
    // An interface texture run: the images already filed as the font (item_state).
    std::unordered_set<std::uint64_t> m_marked_fonts;
};

}  // namespace openrac::renderer
